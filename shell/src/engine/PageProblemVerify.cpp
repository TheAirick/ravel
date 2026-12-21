#include "engine/PageProblemVerify.h"

#include "config/OnboardingManager.h"
#include "config/RavelConfig.h"
#include "engine/CrashDiagnostics.h"
#include "engine/CrashLogStore.h"
#include "engine/RavelWebViewItem.h"
#include "media/MediaController.h"
#include "model/TabManager.h"

#include <fcntl.h>

#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStringList>
#include <QThread>

#include <arpa/inet.h>
#include <chrono>
#include <csignal>
#include <functional>
#include <iostream>
#include <netinet/in.h>
#include <poll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

namespace Ravel {

namespace {

constexpr char kCrashPage[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Crash Probe</title>"
                              "<style>html,body{margin:0;height:100%;background:linear-gradient(135deg,#2563eb,#10b981);"
                              "color:#fff;font:600 28px sans-serif}h1{padding:32px}</style></head>"
                              "<body><h1>A page that will crash</h1><script>window.__probe = 'crash-page';</script></body></html>";
constexpr char kPipPage[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>PiP Probe</title>"
                            "<style>html,body{margin:0;height:100%;background:#7c3aed;color:#fff;font:600 28px sans-serif}"
                            "h1{padding:32px}</style></head><body><h1>Video page</h1>"
                            "<script>window.__probe = 'pip-page';</script></body></html>";
// First load: the gate makes it run `while (true) {}`; a reload gets kHangRecoveredPage.
constexpr char kHangPage[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Hang Probe</title>"
                             "<style>html,body{margin:0;height:100%;background:linear-gradient(135deg,#dc2626,#f59e0b);"
                             "color:#fff;font:600 28px sans-serif}h1{padding:32px}</style></head>"
                             "<body><h1>A page that stops answering</h1><script>window.__probe = 'hang-page';</script></body></html>";
constexpr char kSandboxedPage[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Sandboxed Probe</title>"
                                  "<style>html,body{margin:0;height:100%;background:#334155;color:#fff;font:600 28px sans-serif}"
                                  "h1{padding:32px}</style></head><body><h1>Scripting is off here</h1></body></html>";
constexpr char kSlowPage[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Slow Probe</title></head>"
                             "<body><h1>Finally here</h1><script>window.__probe = 'slow-page';</script></body></html>";
constexpr char kHangRecoveredPage[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Hang Probe</title>"
                                      "<style>html,body{margin:0;height:100%;background:#0f766e;color:#fff;font:600 28px sans-serif}"
                                      "h1{padding:32px}</style></head><body><h1>Back again</h1>"
                                      "<script>window.__probe = 'hang-recovered';</script></body></html>";
// RAV-103: page that freezes itself via setTimeout 4 s after load with zero user input or harness JS.
constexpr char kSpontaneousHangPage[] = "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Spontaneous Hang Probe</title>"
                                        "<style>html,body{margin:0;height:100%;background:#b91c1c;color:#fff;font:600 28px sans-serif}"
                                        "h1{padding:32px}</style></head><body><h1>Freezing on my own</h1>"
                                        "<script>window.__probe = 'spontaneous-hang'; setTimeout(function () { while (true) {} }, 4000);</script></body></html>";

QByteArray httpResponse(char const* body)
{
    QByteArray const payload(body);
    return QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                             "Connection: close\r\nContent-Length: ")
        + QByteArray::number(payload.size()) + QByteArrayLiteral("\r\n\r\n") + payload;
}

// Collects Qt warnings that mention ShaderEffectSource (Qt warns when one renders recursively),
// passing every message on to the previous handler.
QtMessageHandler g_previousMessageHandler = nullptr;
QStringList* g_shaderSourceWarnings = nullptr;
void collectShaderSourceWarnings(QtMsgType type, QMessageLogContext const& context, QString const& message)
{
    if (g_shaderSourceWarnings && message.contains(QStringLiteral("ShaderEffectSource")))
        g_shaderSourceWarnings->append(message);
    if (g_previousMessageHandler)
        g_previousMessageHandler(type, context, message);
}

struct Harness {
    int failures { 0 };

    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("ravel-shell: verify-crash [%1] %2%3")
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

// The card for `tabId`, if it is on screen (opaque enough to read).
QQuickItem* shownCard(QQuickWindow* window, int tabId)
{
    auto* card = findItem(window ? window->contentItem() : nullptr, QStringLiteral("pageProblemCard_%1").arg(tabId));
    return (card && card->isVisible() && card->opacity() > 0.95 && card->property("showing").toBool()) ? card : nullptr;
}

bool pressButton(QQuickItem* card, QString const& name)
{
    auto* button = findItem(card, name);
    return button && button->isVisible() && QMetaObject::invokeMethod(button, "trigger");
}

bool processGone(pid_t pid)
{
    return pid > 1 && !QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid));
}

RavelWebViewItem* waitForPage(TabManager* tabs, int tabId, QString const& probe, int timeoutMs)
{
    RavelWebViewItem* view = nullptr;
    bool const ok = Harness::pumpUntil([&]() {
        view = tabs->webViewForTab(tabId);
        return view && view->webContentPid() > 1 && !view->isLoading() && !view->crashed()
            && Harness::evalJs(view, QStringLiteral("window.__probe || ''"), 800) == probe;
    }, timeoutMs);
    return ok ? view : nullptr;
}

}

PageProblemFixtureServer::~PageProblemFixtureServer()
{
    stop();
}

bool PageProblemFixtureServer::start()
{
    stop();
    int const fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    socklen_t len = sizeof(addr);
    if (::bind(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0
        || ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0
        || ::listen(fd, 16) != 0) {
        ::close(fd);
        return false;
    }
    m_listenFd = fd;
    m_port = ntohs(addr.sin_port);
    m_stop.store(false);
    m_thread = std::thread([this]() { runLoop(); });
    return true;
}

void PageProblemFixtureServer::stop()
{
    m_stop.store(true);
    if (m_thread.joinable())
        m_thread.join();
    for (auto& t : m_slowThreads) {
        if (t.joinable())
            t.join();
    }
    m_slowThreads.clear();
    if (m_listenFd >= 0) {
        ::close(m_listenFd);
        m_listenFd = -1;
    }
    m_port = 0;
}

QString PageProblemFixtureServer::baseUrl() const
{
    return QStringLiteral("http://127.0.0.1:%1").arg(m_port);
}

void PageProblemFixtureServer::runLoop()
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

void PageProblemFixtureServer::answerSlowly(int fd)
{
    // A server that takes longer than the hang threshold to answer: the tab has no document yet,
    // so nothing can answer the hang probe, and that must not read as "not responding".
    m_slowThreads.emplace_back([this, fd]() {
        QElapsedTimer t;
        t.start();
        while (!m_stop.load() && t.elapsed() < kSlowPageDelayMs)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!m_stop.load()) {
            QByteArray const resp = httpResponse(kSlowPage);
            ::send(fd, resp.constData(), static_cast<size_t>(resp.size()), MSG_NOSIGNAL);
        }
        ::close(fd);
    });
}

void PageProblemFixtureServer::handleClient(int fd)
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
    QByteArray path = req.left(req.indexOf('\n')).trimmed().split(' ').value(1);
    if (qsizetype const q = path.indexOf('?'); q >= 0)
        path = path.left(q);

    if (path == "/slow-page") {
        answerSlowly(fd);
        return;
    }
    QByteArray resp;
    if (path == "/crash-page")
        resp = httpResponse(kCrashPage);
    else if (path == "/pip-page")
        resp = httpResponse(kPipPage);
    else if (path == "/sandboxed-page")
        resp = httpResponse(kSandboxedPage).replace(
            "Cache-Control: no-store\r\n",
            "Cache-Control: no-store\r\nContent-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; sandbox\r\n");
    else if (path == "/hang-page")
        resp = httpResponse(m_hangPagesServed.fetch_add(1) == 0 ? kHangPage : kHangRecoveredPage);
    else if (path == "/spontaneous-hang")
        resp = httpResponse(m_spontaneousHangPagesServed.fetch_add(1) == 0 ? kSpontaneousHangPage : kHangRecoveredPage);
    else
        resp = QByteArrayLiteral("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    qsizetype sent = 0;
    while (sent < resp.size()) {
        ssize_t const n = ::send(fd, resp.constData() + sent, static_cast<size_t>(resp.size() - sent), MSG_NOSIGNAL);
        if (n <= 0)
            break;
        sent += n;
    }
    ::close(fd);
}

void runPageProblemVerify(QQmlApplicationEngine& engine, PageProblemFixtureServer const& server, QList<QQmlError> const& qmlWarnings)
{
    Harness h;
    auto* root = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(root);
    auto* tabs = root ? root->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* media = root ? root->findChild<MediaController*>(QStringLiteral("mediaController")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!window || !tabs || !media || !config) {
        h.step(QStringLiteral("bootstrap"), false, QStringLiteral("no window, tab manager or media controller"));
        QCoreApplication::exit(1);
        return;
    }
    QString const base = server.baseUrl();
    QString const shotDir = qEnvironmentVariable("RAVEL_CRASH_SHOT_DIR");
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

    // ---- 1. A page whose renderer is killed shows the crash card ----
    int const tab = tabs->activeTabId();
    RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("crash-page"), 20000);
    h.step(QStringLiteral("1.page-loaded"), view != nullptr);
    if (!view) {
        QCoreApplication::exit(1);
        return;
    }

    // RAV-98 (S5): Ravel disables core dumps (RLIMIT_CORE soft=0) at startup so crashed
    // renderers never leave Sandboxed cookies/text in systemd-coredump, unless RAVEL_ALLOW_CORE_DUMPS=1.
    if (qEnvironmentVariable("RAVEL_ALLOW_CORE_DUMPS") != QStringLiteral("1")) {
        struct rlimit selfLim {};
        struct rlimit helperLim {};
        pid_t const helperPid = static_cast<pid_t>(view->webContentPid());
        bool const selfZero = (::getrlimit(RLIMIT_CORE, &selfLim) == 0) && selfLim.rlim_cur == 0;
        bool const helperZero = (helperPid > 1)
            && (::prlimit(helperPid, RLIMIT_CORE, nullptr, &helperLim) == 0)
            && helperLim.rlim_cur == 0;
        h.step(QStringLiteral("1b.rav98-no-core-dumps"), selfZero && helperZero,
            QStringLiteral("selfSoft=%1 helperPid=%2 helperSoft=%3")
                .arg(static_cast<qulonglong>(selfLim.rlim_cur))
                .arg(static_cast<qint64>(helperPid))
                .arg(static_cast<qulonglong>(helperLim.rlim_cur)));
    }
    pid_t const pid1 = static_cast<pid_t>(view->webContentPid());
    bool const noCardBefore = !shownCard(window, tab) && !view->crashed() && !view->unresponsive();
    ::kill(pid1, SIGKILL);
    QQuickItem* card = nullptr;
    bool const cardShown = Harness::pumpUntil([&]() {
        card = shownCard(window, tab);
        return view->crashed() && card != nullptr;
    }, 10000);
    // Match step 8: SIGKILL closes the IPC socket and shows the card before SIGCHLD/waitpid
    // necessarily reaps the zombie out of /proc on a slower host, so wait briefly for reaping.
    bool const pidGone = Harness::pumpUntil([&]() { return processGone(pid1); }, 3000);
    QString const cardKind = card ? card->property("kind").toString() : QString();
    h.step(QStringLiteral("2.kill-renderer-shows-crash-card"),
        noCardBefore && cardShown && !view->crashedForMemory() && card && cardKind == QStringLiteral("crash")
            && pidGone,
        QStringLiteral("pid %1 killed, before=%2 crashed=%3 mem=%4 card=%5 kind=%6 gone=%7 url=%8")
            .arg(pid1).arg(noCardBefore).arg(view->crashed()).arg(view->crashedForMemory())
            .arg(card != nullptr).arg(cardKind).arg(pidGone).arg(view->crashedUrl()));
    Harness::pumpMs(300);
    shoot(QStringLiteral("crash-card"));

    // The card's frosted glass must never sample a layer that contains the card itself: on the
    // GPU path that is recursive rendering (the software renderer only draws the opaque fallback,
    // so screenshots can't show it).
    {
        QQuickItem* bg = card ? card->property("glassBackground").value<QQuickItem*>() : nullptr;
        QQuickItem* frost = bg ? findItem(bg, QStringLiteral("glassBackgroundFrosted")) : nullptr;
        auto* source = frost ? frost->property("sourceItem").value<QQuickItem*>() : nullptr;
        bool sourceIsAncestor = false;
        for (QQuickItem* up = frost; up && source; up = up->parentItem())
            sourceIsAncestor = sourceIsAncestor || up == source;
        bool const software = window->rendererInterface()
            && window->rendererInterface()->graphicsApi() == QSGRendererInterface::Software;
        bool gpuOk = true;
        QString gpuDetail = QStringLiteral("software renderer: opaque fallback");
        if (frost && !software) {
            // Turn glass on (a test compositor has no blur protocol) so the real blur path runs.
            QStringList warnings;
            g_shaderSourceWarnings = &warnings;
            g_previousMessageHandler = qInstallMessageHandler(collectShaderSourceWarnings);
            config->setPlatformCapabilitiesForTesting(/*compositorBlurSupported=*/true, /*offscreen=*/false, /*tilingDesktop=*/false);
            bool const blurring = Harness::pumpUntil([&]() { return frost->property("gpuBlurEnabled").toBool(); }, 3000);
            Harness::pumpMs(600);
            shoot(QStringLiteral("crash-card-gpu"));
            qInstallMessageHandler(g_previousMessageHandler);
            g_shaderSourceWarnings = nullptr;
            gpuOk = blurring && warnings.isEmpty();
            gpuDetail = QStringLiteral("GPU blur running=%1, ShaderEffectSource warnings=%2%3")
                            .arg(blurring)
                            .arg(warnings.size())
                            .arg(warnings.isEmpty() ? QString() : QStringLiteral(": ") + warnings.first());
        }
        h.step(QStringLiteral("2b.frost-samples-page-not-itself"), frost && source && !sourceIsAncestor && gpuOk,
            QStringLiteral("source=%1, %2").arg(source ? source->objectName() + QStringLiteral(" ") + QString::fromLatin1(source->metaObject()->className()) : QStringLiteral("none"), gpuDetail));
    }

    // RAV-144: "Copy details" on the crash card copies the build, reason, sanitized URL, PID,
    // and any captured renderer crash lines to the clipboard, and toggles brief feedback.
    {
        if (auto* cb = QGuiApplication::clipboard())
            cb->setText(QString(), QClipboard::Clipboard);
        bool const copiedPressed = card && pressButton(card, QStringLiteral("pageProblemCopyDetailsButton"));
        Harness::pumpMs(50);
        QString const copiedText = QGuiApplication::clipboard()
            ? QGuiApplication::clipboard()->text(QClipboard::Clipboard)
            : QString();
        bool const feedbackOn = card && card->property("copiedFeedback").toBool();
        bool const hasBuild = copiedText.contains(QStringLiteral("Ravel:"))
            && copiedText.contains(QStringLiteral("Engine: Ladybird"));
        bool const hasReason = copiedText.contains(QStringLiteral("Reason: ProcessCrash"));
        bool const hasOriginOnly = copiedText.contains(QStringLiteral("URL: http://127.0.0.1:"))
            && !copiedText.contains(QStringLiteral("/crash-page"));
        bool const noBannerLeak = !copiedText.contains(QStringLiteral("Last page loaded:"));
        bool const hasPid = copiedText.contains(QStringLiteral("Renderer PID: %1").arg(pid1));
        bool const hasEngineOutput = copiedText.contains(QStringLiteral("Engine output:"));
        h.step(QStringLiteral("2c.copy-crash-details"),
            copiedPressed && feedbackOn && hasBuild && hasReason && hasOriginOnly && noBannerLeak && hasPid && hasEngineOutput,
            QStringLiteral("pressed=%1 feedback=%2 build=%3 reason=%4 originOnly=%5 noBanner=%6 pid=%7 output=%8 len=%9")
                .arg(copiedPressed).arg(feedbackOn).arg(hasBuild).arg(hasReason).arg(hasOriginOnly)
                .arg(noBannerLeak).arg(hasPid).arg(hasEngineOutput).arg(copiedText.size()));
    }

    // The memory-limit card (upstream's ExceededMemoryLimit; can't be triggered on demand).
    view->setCrashStateForTesting(true, true);
    Harness::pumpMs(250);
    card = shownCard(window, tab);
    h.step(QStringLiteral("3.memory-card-text"), card && card->property("kind").toString() == QStringLiteral("memory")
            && card->property("titleText").toString() == QStringLiteral("This page used too much memory"));
    shoot(QStringLiteral("crash-card-memory"));
    view->setCrashStateForTesting(true, false);
    Harness::pumpMs(150);

    // ---- 2. Reload on the card brings the page back in a new renderer ----
    // Repeated kReloadRounds times (crash, card, Reload, page back): a race between the reload and
    // the replacement renderer showed up only in some runs, mostly on the GPU path.
    constexpr int kReloadRounds = 20;
    int reloadPasses = 0;
    QString firstReloadFailure;
    pid_t lastPid = pid1;
    for (int round = 0; round < kReloadRounds; ++round) {
        QElapsedTimer roundClock;
        roundClock.start();
        bool crashedAgain = true;
        if (round > 0) {
            // Crash the page again; round 0 reuses the crash from step 2.
            RavelWebViewItem* live = tabs->webViewForTab(tab);
            pid_t const livePid = live ? static_cast<pid_t>(live->webContentPid()) : 0;
            crashedAgain = livePid > 1 && ::kill(livePid, SIGKILL) == 0
                && Harness::pumpUntil([&]() {
                       RavelWebViewItem* v = tabs->webViewForTab(tab);
                       return v && v->crashed() && shownCard(window, tab) != nullptr;
                   }, 10000);
            lastPid = livePid;
        }
        card = shownCard(window, tab);
        bool const pressed = crashedAgain && card && pressButton(card, QStringLiteral("pageProblemReloadButton"));
        RavelWebViewItem* back = pressed ? waitForPage(tabs, tab, QStringLiteral("crash-page"), 15000) : nullptr;
        bool const cardGone = back && Harness::pumpUntil([&]() { return !shownCard(window, tab) && !back->crashed(); }, 3000);
        bool const ok = pressed && back && cardGone && back->webContentPid() > 1 && back->webContentPid() != lastPid;
        if (ok) {
            ++reloadPasses;
            continue;
        }
        if (firstReloadFailure.isEmpty()) {
            RavelWebViewItem* const nowView = tabs->webViewForTab(tab);
            firstReloadFailure = QStringLiteral("round %1 after %2 ms: crashed=%3 pressed=%4 loaded=%5 cardGone=%6 "
                                                "(view: pid %7 crashed=%8 loading=%9 url=%10)")
                                     .arg(round)
                                     .arg(roundClock.elapsed())
                                     .arg(crashedAgain)
                                     .arg(pressed)
                                     .arg(back != nullptr)
                                     .arg(cardGone)
                                     .arg(nowView ? nowView->webContentPid() : -1)
                                     .arg(nowView && nowView->crashed())
                                     .arg(nowView && nowView->isLoading())
                                     .arg(nowView ? nowView->url() : QString());
        }
        // Leave the tab usable for the next round and the steps after this one.
        if (RavelWebViewItem* v = tabs->webViewForTab(tab))
            v->reload();
        waitForPage(tabs, tab, QStringLiteral("crash-page"), 15000);
    }
    h.step(QStringLiteral("4.reload-brings-page-back"), reloadPasses == kReloadRounds,
        QStringLiteral("%1/%2 rounds%3").arg(reloadPasses).arg(kReloadRounds).arg(firstReloadFailure.isEmpty() ? QString() : QStringLiteral("; first failure: ") + firstReloadFailure));

    // ---- 3. A page stuck in while (true) {} shows the notice within the threshold ----
    int const hangTab = tabs->createTab(base + QStringLiteral("/hang-page"), true, -1, true);
    RavelWebViewItem* hangView = waitForPage(tabs, hangTab, QStringLiteral("hang-page"), 15000);
    // Start the loop without waiting for an answer (there will never be one); the clock starts as
    // the request leaves, so the page can only have hung slightly later than this.
    bool const hangStarted = hangView != nullptr;
    QElapsedTimer hangClock;
    if (hangView) {
        hangView->evaluateJavaScript(QStringLiteral("(function () { while (true) {} })()"), [](QString const&) { });
        hangClock.start();
    }
    h.step(QStringLiteral("5.hang-page-loaded"), hangStarted);
    bool hungShown = false;
    qint64 noticeAfterMs = -1;
    if (hangView && hangStarted) {
        // Threshold is counted from the first unanswered ping (which leaves within kHangHealthyPingMs
        // of the freeze), so the notice never fires early (< kHangThresholdMs) and always shows
        // within kHangThresholdMs + kHangHealthyPingMs + 1 s.
        int const budget = RavelWebViewItem::kHangThresholdMs + RavelWebViewItem::kHangHealthyPingMs + 1000;
        int const earliest = RavelWebViewItem::kHangThresholdMs - RavelWebViewItem::kHangProbeTickMs;
        hungShown = Harness::pumpUntil([&]() {
            card = shownCard(window, hangTab);
            return hangView->unresponsive() && card != nullptr;
        }, budget + 3000);
        noticeAfterMs = hangClock.elapsed();
        h.step(QStringLiteral("6.hang-notice-within-threshold"),
            hungShown && noticeAfterMs <= budget && noticeAfterMs >= earliest && card && card->property("kind").toString() == QStringLiteral("hang")
                && !hangView->crashed(),
            QStringLiteral("shown after %1 ms (threshold %2 ms, window %3..%4 ms)").arg(noticeAfterMs).arg(RavelWebViewItem::kHangThresholdMs).arg(earliest).arg(budget));
        Harness::pumpMs(300);
        shoot(QStringLiteral("hang-notice"));
    }

    // Wait hides the notice; the page is still stuck, so it comes back after the longer wait.
    if (hangView && hungShown) {
        card = shownCard(window, hangTab);
        bool const waited = card && pressButton(card, QStringLiteral("pageProblemWaitButton"));
        bool const hidden = waited && Harness::pumpUntil([&]() { return !hangView->unresponsive() && !shownCard(window, hangTab); }, 2000);
        QElapsedTimer againClock;
        againClock.start();
        bool const backAgain = hidden && Harness::pumpUntil([&]() { return hangView->unresponsive() && shownCard(window, hangTab); },
                                             2 * RavelWebViewItem::kHangThresholdMs + 4000);
        h.step(QStringLiteral("7.wait-hides-then-asks-again"), waited && hidden && backAgain,
            QStringLiteral("shown again after %1 ms").arg(againClock.elapsed()));

        // Reload ends the stuck renderer and loads the page again in a fresh one.
        pid_t const stuckPid = static_cast<pid_t>(hangView->webContentPid());
        card = shownCard(window, hangTab);
        bool const reloadPressed = card && pressButton(card, QStringLiteral("pageProblemReloadButton"));
        RavelWebViewItem* recovered = reloadPressed ? waitForPage(tabs, hangTab, QStringLiteral("hang-recovered"), 15000) : nullptr;
        bool const noCard = recovered && Harness::pumpUntil([&]() { return !shownCard(window, hangTab); }, 3000);
        h.step(QStringLiteral("8.reload-ends-stuck-renderer"),
            reloadPressed && recovered && noCard && !recovered->crashed() && !recovered->unresponsive()
                && Harness::pumpUntil([&]() { return processGone(stuckPid); }, 3000),
            QStringLiteral("stuck pid %1 gone=%2, new pid %3").arg(stuckPid).arg(processGone(stuckPid)).arg(recovered ? recovered->webContentPid() : 0));
        // A healthy visible page never shows the notice.
        Harness::pumpMs(RavelWebViewItem::kHangThresholdMs + 2 * RavelWebViewItem::kHangProbeTickMs);
        h.step(QStringLiteral("9.healthy-page-no-notice"),
            recovered && !recovered->unresponsive() && !shownCard(window, hangTab),
            QStringLiteral("unresponsive=%1").arg(recovered && recovered->unresponsive()));
    }

    // ---- 3b. No false alarms: a page with scripting off, and a slow first load ----
    // A page served with CSP `sandbox` runs no scripts but still answers the probe (with
    // `undefined`): it is alive and never gets the notice.
    int const sandboxTab = tabs->createTab(base + QStringLiteral("/sandboxed-page"), true, -1, true);
    RavelWebViewItem* sandboxView = nullptr;
    bool const sandboxLoaded = Harness::pumpUntil([&]() {
        sandboxView = tabs->webViewForTab(sandboxTab);
        return sandboxView && sandboxView->webContentPid() > 1 && !sandboxView->isLoading()
            && sandboxView->title() == QStringLiteral("Sandboxed Probe");
    }, 15000);
    bool const sandboxNotice = sandboxLoaded && Harness::pumpUntil([&]() {
        return sandboxView->unresponsive() || shownCard(window, sandboxTab) != nullptr;
    }, RavelWebViewItem::kHangThresholdMs + 3000);
    // The fixture must really run no scripts, or this step proves nothing.
    bool const scriptingOff = sandboxLoaded
        && Harness::evalJs(sandboxView, QStringLiteral("'scripted'"), 1500) != QStringLiteral("scripted");
    h.step(QStringLiteral("9b.scripting-off-page-no-notice"),
        sandboxLoaded && scriptingOff && !sandboxNotice && sandboxView->hangProbeHeardFromPageForTesting(),
        QStringLiteral("loaded=%1 scriptingOff=%2 notice=%3 answered=%4")
            .arg(sandboxLoaded)
            .arg(scriptingOff)
            .arg(sandboxNotice)
            .arg(sandboxView && sandboxView->hangProbeHeardFromPageForTesting()));
    tabs->closeTab(sandboxTab);

    // A new tab whose server takes longer than the threshold to answer has no document to answer
    // the probe yet; that is a slow load, not a hung page.
    int const slowTab = tabs->createTab(base + QStringLiteral("/slow-page"), true, -1, true);
    QElapsedTimer slowClock;
    slowClock.start();
    bool const slowNotice = Harness::pumpUntil([&]() {
        auto* v = tabs->webViewForTab(slowTab);
        return (v && v->unresponsive()) || shownCard(window, slowTab) != nullptr;
    }, RavelWebViewItem::kHangThresholdMs + 3000);
    RavelWebViewItem* slowView = tabs->webViewForTab(slowTab);
    bool const stillLoading = slowClock.elapsed() < PageProblemFixtureServer::kSlowPageDelayMs;
    h.step(QStringLiteral("9c.slow-first-load-no-notice"),
        !slowNotice && stillLoading && slowView && slowView->webContentPid() > 1 && !slowView->crashed(),
        QStringLiteral("notice=%1 after %2 ms, server answers at %3 ms")
            .arg(slowNotice)
            .arg(slowClock.elapsed())
            .arg(PageProblemFixtureServer::kSlowPageDelayMs));
    tabs->closeTab(slowTab);

    // ---- 3c. A page that hangs while its tab is in the background shows the notice once the
    // user comes back (being hidden must not make it look like a page that never answered) ----
    {
        // On its own site (localhost, not 127.0.0.1), so its renderer is its own and ending it
        // below touches no other tab.
        QString const otherBase = QString(base).replace(QStringLiteral("127.0.0.1"), QStringLiteral("localhost"));
        int const backTab = tabs->createTab(otherBase + QStringLiteral("/crash-page"), true, -1, true);
        RavelWebViewItem* backView = waitForPage(tabs, backTab, QStringLiteral("crash-page"), 15000);
        bool const answered = backView && Harness::pumpUntil([&]() { return backView->hangProbeHeardFromPageForTesting(); }, 5000);
        // Hang a moment later, once another tab is in front (one expression: evaluateJavaScript
        // wraps it in `const __rv = (...)`).
        bool const armed = answered
            && Harness::evalJs(backView, QStringLiteral("(setTimeout(function () { while (true) {} }, 1500), 'armed')"), 3000)
                == QStringLiteral("armed");
        int const frontTab = tabs->createTab(base + QStringLiteral("/crash-page"), true, -1, true);
        RavelWebViewItem* frontView = waitForPage(tabs, frontTab, QStringLiteral("crash-page"), 15000);
        bool const otherRenderer = frontView && backView && frontView->webContentPid() != backView->webContentPid();
        // Hung in the background for a while, well past the hang start.
        Harness::pumpMs(4000);
        bool const quietWhileHidden = backView && !backView->unresponsive() && !backView->hangProbeTimerActiveForTesting();
        tabs->activateTab(backTab);
        QElapsedTimer backClock;
        backClock.start();
        int const budget = RavelWebViewItem::kHangThresholdMs + 2 * RavelWebViewItem::kHangProbeTickMs + 1000;
        bool const shownAfterBack = backView && Harness::pumpUntil([&]() {
            QQuickItem* c = shownCard(window, backTab);
            return backView->unresponsive() && c && c->property("kind").toString() == QStringLiteral("hang");
        }, budget + 3000);
        qint64 const backAfterMs = backClock.elapsed();
        h.step(QStringLiteral("9d.hung-in-background-notice-on-return"),
            answered && armed && otherRenderer && quietWhileHidden && shownAfterBack && backAfterMs <= budget,
            QStringLiteral("answered=%1 armed=%7 otherRenderer=%2 quietWhileHidden=%3 shown=%4 after %5 ms (budget %6 ms)")
                .arg(answered)
                .arg(otherRenderer)
                .arg(quietWhileHidden)
                .arg(shownAfterBack)
                .arg(backAfterMs)
                .arg(budget)
                .arg(armed));
        // Clean up: Reload ends the stuck renderer, then both tabs close.
        if (QQuickItem* c = shownCard(window, backTab))
            pressButton(c, QStringLiteral("pageProblemReloadButton"));
        waitForPage(tabs, backTab, QStringLiteral("crash-page"), 15000);
        tabs->closeTab(frontTab);
        tabs->closeTab(backTab);
    }

    // ---- 3d. RAV-103: a visible page that freezes by itself after loading (no input, no harness JS)
    // still gets the "not responding" notice within threshold + healthy-ping interval + margin ----
    {
        QString const otherBase = QString(base).replace(QStringLiteral("127.0.0.1"), QStringLiteral("localhost"));
        int const spontTab = tabs->createTab(otherBase + QStringLiteral("/spontaneous-hang"), true, -1, true);
        RavelWebViewItem* spontView = nullptr;
        bool const spontLoaded = Harness::pumpUntil([&]() {
            spontView = tabs->webViewForTab(spontTab);
            return spontView && spontView->webContentPid() > 1 && !spontView->isLoading()
                && spontView->title() == QStringLiteral("Spontaneous Hang Probe");
        }, 15000);
        QElapsedTimer spontClock;
        spontClock.start();
        // Page freezes 4 s after its inline script runs; notice must arrive within
        // 4 s + kHangThresholdMs + kHangHealthyPingMs + margin, with zero harness JS or input.
        int const freezeDelayMs = 4000;
        int const earliest = freezeDelayMs + RavelWebViewItem::kHangThresholdMs - 1500;
        int const budget = freezeDelayMs + RavelWebViewItem::kHangThresholdMs + RavelWebViewItem::kHangHealthyPingMs + 2000;
        QQuickItem* spontCard = nullptr;
        bool const spontShown = spontLoaded && Harness::pumpUntil([&]() {
            spontCard = shownCard(window, spontTab);
            return spontView->unresponsive() && spontCard != nullptr;
        }, budget + 3000);
        qint64 const spontMs = spontClock.elapsed();
        h.step(QStringLiteral("9e.spontaneous-hang-notice"),
            spontLoaded && spontShown && spontMs >= earliest && spontMs <= budget
                && spontCard && spontCard->property("kind").toString() == QStringLiteral("hang")
                && !spontView->crashed(),
            QStringLiteral("loaded=%1 shown=%2 after %3 ms (window %4..%5 ms)")
                .arg(spontLoaded).arg(spontShown).arg(spontMs).arg(earliest).arg(budget));
        if (QQuickItem* c = shownCard(window, spontTab))
            pressButton(c, QStringLiteral("pageProblemReloadButton"));
        waitForPage(tabs, spontTab, QStringLiteral("hang-recovered"), 15000);
        tabs->closeTab(spontTab);
    }

    // ---- 4. A page crashing in Picture-in-Picture leaves PiP and shows its card ----
    // PiP opens the way people use it: a playing video tab is left for another tab (Auto-PiP),
    // like --verify-media-mpris does.
    int const pipTab = tabs->createTab(base + QStringLiteral("/pip-page"), true, -1, true);
    RavelWebViewItem* pipView = waitForPage(tabs, pipTab, QStringLiteral("pip-page"), 15000);
    bool pipEntered = false;
    if (pipView) {
        media->setMediaStateForTesting(pipTab, {
                                                   { QStringLiteral("title"), QStringLiteral("PiP Probe") },
                                                   { QStringLiteral("isPlaying"), true },
                                                   { QStringLiteral("hasVideo"), true },
                                                   { QStringLiteral("videoWidth"), 640 },
                                                   { QStringLiteral("videoHeight"), 360 },
                                                   { QStringLiteral("positionSec"), 24.0 },
                                                   { QStringLiteral("durationSec"), 180.0 },
                                               });
        Harness::pumpMs(100);
        tabs->activateTab(hangTab);
        pipEntered = Harness::pumpUntil([&]() { return media->pipActive() && media->pipTabId() == pipTab && pipView->pipHosted(); }, 3000);
        if (!pipEntered) {
            media->enterPip(pipTab);
            pipEntered = Harness::pumpUntil([&]() { return media->pipActive() && media->pipTabId() == pipTab && pipView->pipHosted(); }, 3000);
        }
    }
    h.step(QStringLiteral("10.pip-entered"), pipEntered,
        QStringLiteral("view=%1 pipActive=%2 pipTabId=%3 (want %4) pipHosted=%5")
            .arg(pipView != nullptr)
            .arg(media->pipActive())
            .arg(media->pipTabId())
            .arg(pipTab)
            .arg(pipView && pipView->pipHosted()));
    if (pipEntered) {
        pid_t const pipPid = static_cast<pid_t>(pipView->webContentPid());
        ::kill(pipPid, SIGKILL);
        // PiP closes (its small window has no room for the card) and the tab keeps the card.
        bool const pipClosed = Harness::pumpUntil([&]() {
            return pipView->crashed() && !media->pipActive() && !pipView->pipHosted();
        }, 10000);
        tabs->activateTab(pipTab);
        bool const cardOnTab = pipClosed && Harness::pumpUntil([&]() { return shownCard(window, pipTab) != nullptr; }, 3000);
        h.step(QStringLiteral("11.pip-crash-closes-pip-and-shows-card"), pipClosed && cardOnTab,
            QStringLiteral("crashed=%1 pipActive=%2 card=%3").arg(pipView->crashed()).arg(media->pipActive()).arg(cardOnTab));
        if (QQuickItem* pipCard = shownCard(window, pipTab))
            pressButton(pipCard, QStringLiteral("pageProblemReloadButton"));
        waitForPage(tabs, pipTab, QStringLiteral("pip-page"), 15000);
    }

    // RAV-144: Mini Ravel (PeekWindow) shows the shared PageProblemCard when its renderer
    // crashes, copies sanitized crash details, and recovers in a new renderer on Reload.
    {
        auto* peekWin = root->findChild<QQuickWindow*>(QStringLiteral("peekWindow"));
        QString const peekUrl = base + QStringLiteral("/crash-page?secret=redact-me#frag");
        bool const opened = peekWin && QMetaObject::invokeMethod(
            root,
            "openPeekWindow",
            Q_ARG(QVariant, peekUrl),
            Q_ARG(QVariant, false));
        RavelWebViewItem* peekView = nullptr;
        bool const peekLoaded = opened && Harness::pumpUntil([&]() {
            peekView = peekWin->property("activeWebView").value<RavelWebViewItem*>();
            return peekWin->isVisible()
                && peekWin->property("peekActive").toBool()
                && peekView && peekView->webContentPid() > 1
                && !peekView->isLoading() && !peekView->crashed()
                && Harness::evalJs(peekView, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("crash-page");
        }, 15000);

        auto shownPeekCard = [&]() -> QQuickItem* {
            if (!peekWin || !peekWin->contentItem())
                return nullptr;
            QQuickItem* c = findItem(peekWin->contentItem(), QStringLiteral("peekPageProblemCard"));
            return (c && c->isVisible() && c->property("showing").toBool()) ? c : nullptr;
        };

        bool const noPeekCardBefore = peekLoaded && !shownPeekCard();
        pid_t const peekPid1 = peekLoaded ? static_cast<pid_t>(peekView->webContentPid()) : 0;
        if (peekPid1 > 1)
            ::kill(peekPid1, SIGKILL);

        QQuickItem* peekCard = nullptr;
        bool const peekCardShown = peekPid1 > 1 && Harness::pumpUntil([&]() {
            peekCard = shownPeekCard();
            return peekView && peekView->crashed() && peekCard != nullptr;
        }, 10000);
        bool const peekKindOk = peekCard
            && peekCard->property("kind").toString() == QStringLiteral("crash")
            && peekCard->property("titleText").toString() == QStringLiteral("This page crashed");

        bool peekFrostSafe = false;
        if (peekCard) {
            QQuickItem* bg = peekCard->property("glassBackground").value<QQuickItem*>();
            QQuickItem* frost = bg ? findItem(bg, QStringLiteral("glassBackgroundFrosted")) : nullptr;
            auto* source = frost ? frost->property("sourceItem").value<QQuickItem*>() : nullptr;
            bool sourceIsAncestor = false;
            for (QQuickItem* up = frost; up && source; up = up->parentItem())
                sourceIsAncestor = sourceIsAncestor || up == source;
            peekFrostSafe = frost && source && !sourceIsAncestor;
        }

        if (auto* cb = QGuiApplication::clipboard())
            cb->setText(QString(), QClipboard::Clipboard);
        bool const peekCopied = peekCard && pressButton(peekCard, QStringLiteral("pageProblemCopyDetailsButton"));
        Harness::pumpMs(50);
        QString const peekClip = QGuiApplication::clipboard()
            ? QGuiApplication::clipboard()->text(QClipboard::Clipboard)
            : QString();
        bool const peekDetailsOk = peekCopied
            && peekClip.contains(QStringLiteral("Reason: ProcessCrash"))
            && peekClip.contains(QStringLiteral("URL: http://127.0.0.1:"))
            && !peekClip.contains(QStringLiteral("/crash-page"))
            && !peekClip.contains(QStringLiteral("redact-me"))
            && !peekClip.contains(QStringLiteral("#frag"))
            && !peekClip.contains(QStringLiteral("Last page loaded:"));

        bool const peekReloadPressed = peekCard && pressButton(peekCard, QStringLiteral("pageProblemReloadButton"));
        bool const peekRecovered = peekReloadPressed && Harness::pumpUntil([&]() {
            return peekView && peekView->webContentPid() > 1
                && peekView->webContentPid() != peekPid1
                && !peekView->isLoading() && !peekView->crashed()
                && !shownPeekCard()
                && Harness::evalJs(peekView, QStringLiteral("window.__probe || ''"), 800) == QStringLiteral("crash-page");
        }, 15000);

        if (peekWin && peekWin->property("peekActive").toBool())
            QMetaObject::invokeMethod(peekWin, "dismissPeek");
        Harness::pumpMs(200);

        h.step(QStringLiteral("11b.peek-crash-card-and-reload"),
            peekLoaded && noPeekCardBefore && peekCardShown && peekKindOk && peekFrostSafe
                && peekDetailsOk && peekRecovered,
            QStringLiteral("loaded=%1 before=%2 shown=%3 kind=%4 frost=%5 copy=%6 recovered=%7")
                .arg(peekLoaded).arg(noPeekCardBefore).arg(peekCardShown).arg(peekKindOk)
                .arg(peekFrostSafe).arg(peekDetailsOk).arg(peekRecovered));
    }

    // RAV-144: End-to-end renderer stderr -> crash card Copy details, origin-only URL reduction,
    // no cross-tab banner bleed, and purge on tab close (adopted from review fixture).
    {
        QString const otherBase = QString(base).replace(QStringLiteral("127.0.0.1"), QStringLiteral("localhost"));
        int const vTab = tabs->createTab(otherBase + QStringLiteral("/crash-page"), true, -1, true);
        RavelWebViewItem* vView = waitForPage(tabs, vTab, QStringLiteral("crash-page"), 15000);
        pid_t const vPid = vView ? static_cast<pid_t>(vView->webContentPid()) : 0;
        char selfBuf[256] = {};
        char rendBuf[256] = {};
        ::readlink("/proc/self/fd/2", selfBuf, sizeof(selfBuf) - 1);
        if (vPid > 1)
            ::readlink(QStringLiteral("/proc/%1/fd/2").arg(vPid).toLocal8Bit().constData(), rendBuf, sizeof(rendBuf) - 1);
        bool const samePipe = vPid > 1 && QByteArray(selfBuf).startsWith("pipe:") && QByteArray(selfBuf) == QByteArray(rendBuf);
        bool wrote = false;
        if (vPid > 1) {
            int const fd = ::open(QStringLiteral("/proc/%1/fd/2").arg(vPid).toLocal8Bit().constData(), O_WRONLY | O_CLOEXEC);
            if (fd >= 0) {
                QByteArray const text = QByteArrayLiteral(
                    "VERIFICATION FAILED: !m_review_fixture.is_null() at ./Libraries/LibWeb/Review/Fixture.cpp:144\n"
                    "#0 0x00007f0000001234 in Web::Review::Fixture::explode() at ./Libraries/LibWeb/Review/Fixture.cpp:144\n"
                    "Loaded https://gemini.google.com/app/c0ffee1234?token=SECRET-TOKEN#frag\n");
                wrote = ::write(fd, text.constData(), text.size()) == text.size();
                ::close(fd);
            }
            Harness::pumpMs(50);
            ::kill(vPid, SIGABRT);
        }
        QQuickItem* vCard = nullptr;
        bool const vShown = wrote && Harness::pumpUntil([&]() {
            vCard = shownCard(window, vTab);
            return vView && vView->crashed() && vCard != nullptr;
        }, 10000);
        if (auto* cb = QGuiApplication::clipboard())
            cb->setText(QString(), QClipboard::Clipboard);
        bool const vCopied = vCard && pressButton(vCard, QStringLiteral("pageProblemCopyDetailsButton"));
        Harness::pumpMs(50);
        QString const vClip = QGuiApplication::clipboard()
            ? QGuiApplication::clipboard()->text(QClipboard::Clipboard)
            : QString();
        bool const hasVerify = vClip.contains(QStringLiteral("VERIFICATION FAILED: !m_review_fixture.is_null() at ./Libraries/LibWeb/Review/Fixture.cpp:144"));
        bool const hasFrame = vClip.contains(QStringLiteral("Web::Review::Fixture::explode()"));
        bool const originOnly = vClip.contains(QStringLiteral("Loaded https://gemini.google.com"))
            && !vClip.contains(QStringLiteral("/app/c0ffee1234"))
            && !vClip.contains(QStringLiteral("SECRET-TOKEN"))
            && !vClip.contains(QStringLiteral("#frag"));
        bool const noBannerBleed = !vClip.contains(QStringLiteral("Last page loaded:"))
            && !vClip.contains(QStringLiteral("spontaneous-hang"));
        tabs->closeTab(vTab);
        Harness::pumpMs(250);
        qint64 const afterCloseMs = CrashDiagnostics::nowMonotonicMs();
        bool const purgedAfterClose = CrashDiagnostics::recentCrashLinesForPid(0, afterCloseMs).isEmpty()
            && CrashDiagnostics::recentCrashLinesForPid(vPid, afterCloseMs).isEmpty();
        h.step(QStringLiteral("11c.verify-text-from-renderer-stderr-reaches-card"),
            samePipe && wrote && vShown && vCopied && hasVerify && hasFrame && originOnly && noBannerBleed && purgedAfterClose,
            QStringLiteral("samePipe=%1 wrote=%2 shown=%3 copied=%4 verify=%5 frame=%6 originOnly=%7 noBanner=%8 purged=%9")
                .arg(samePipe).arg(wrote).arg(vShown).arg(vCopied).arg(hasVerify)
                .arg(hasFrame).arg(originOnly).arg(noBannerBleed).arg(purgedAfterClose));
    }

    // RAV-144: Two-crash Sandboxed + Shared isolation: a Sandboxed renderer's abort output and
    // origin must never bleed into a Shared tab's crash copy, and closing the Sandboxed tab
    // clears its lines immediately.
    {
        QString const prevWs = tabs->activeWorkspaceId();
        QString const sbWs = tabs->createWorkspace(QStringLiteral("Crash Sandbox"));
        config->setSpaceLoginsMode(sbWs, QStringLiteral("sandboxed"));
        Harness::pumpMs(50);
        tabs->switchWorkspace(sbWs);
        QString const otherBase = QString(base).replace(QStringLiteral("127.0.0.1"), QStringLiteral("localhost"));
        int const sbTab = tabs->createTab(otherBase + QStringLiteral("/crash-page?sb=1"), true, -1, true);
        RavelWebViewItem* sbView = waitForPage(tabs, sbTab, QStringLiteral("crash-page"), 15000);
        bool const sbPrivate = sbView && sbView->privateSession();
        pid_t const sbPid = sbView ? static_cast<pid_t>(sbView->webContentPid()) : 0;
        bool sbWrote = false;
        if (sbPid > 1) {
            int const fd = ::open(QStringLiteral("/proc/%1/fd/2").arg(sbPid).toLocal8Bit().constData(), O_WRONLY | O_CLOEXEC);
            if (fd >= 0) {
                QByteArray const text = QByteArrayLiteral(
                    "UNEXPECTED ERROR: sandboxed-only-marker at ./Libraries/LibWeb/Test.cpp:42\n"
                    "Loaded https://sandbox-secret.example/private/999?tok=xyz\n");
                sbWrote = ::write(fd, text.constData(), text.size()) == text.size();
                ::close(fd);
            }
            Harness::pumpMs(50);
            ::kill(sbPid, SIGABRT);
        }
        QQuickItem* sbCard = nullptr;
        bool const sbShown = sbWrote && Harness::pumpUntil([&]() {
            sbCard = shownCard(window, sbTab);
            return sbView && sbView->crashed() && sbCard != nullptr;
        }, 10000);
        if (auto* cb = QGuiApplication::clipboard())
            cb->setText(QString(), QClipboard::Clipboard);
        bool const sbCopied = sbCard && pressButton(sbCard, QStringLiteral("pageProblemCopyDetailsButton"));
        Harness::pumpMs(50);
        QString const sbClip = QGuiApplication::clipboard()
            ? QGuiApplication::clipboard()->text(QClipboard::Clipboard)
            : QString();
        bool const sbSelfOk = sbCopied
            && sbClip.contains(QStringLiteral("sandboxed-only-marker"))
            && sbClip.contains(QStringLiteral("https://sandbox-secret.example"))
            && !sbClip.contains(QStringLiteral("/private/999"))
            && !sbClip.contains(QStringLiteral("tok=xyz"))
            && sbClip.contains(QStringLiteral("Session: sandboxed"));

        // Now switch back to Shared Space and crash a Shared tab while the Sandboxed tab is still open.
        tabs->switchWorkspace(prevWs);
        int const shTab = tabs->createTab(base + QStringLiteral("/crash-page?shared=1"), true, -1, true);
        RavelWebViewItem* shView = waitForPage(tabs, shTab, QStringLiteral("crash-page"), 15000);
        pid_t const shPid = shView ? static_cast<pid_t>(shView->webContentPid()) : 0;
        if (shPid > 1)
            ::kill(shPid, SIGKILL);
        QQuickItem* shCard = nullptr;
        bool const shShown = shPid > 1 && Harness::pumpUntil([&]() {
            shCard = shownCard(window, shTab);
            return shView && shView->crashed() && shCard != nullptr;
        }, 10000);
        if (auto* cb = QGuiApplication::clipboard())
            cb->setText(QString(), QClipboard::Clipboard);
        bool const shCopied = shCard && pressButton(shCard, QStringLiteral("pageProblemCopyDetailsButton"));
        Harness::pumpMs(50);
        QString const shClip = QGuiApplication::clipboard()
            ? QGuiApplication::clipboard()->text(QClipboard::Clipboard)
            : QString();
        bool const noSandboxedBleed = shCopied
            && !shClip.contains(QStringLiteral("sandboxed-only-marker"))
            && !shClip.contains(QStringLiteral("sandbox-secret.example"))
            && !shClip.contains(QStringLiteral("Last page loaded:"));

        tabs->closeTab(sbTab);
        tabs->closeTab(shTab);
        tabs->deleteWorkspace(sbWs);
        Harness::pumpMs(250);
        qint64 const afterCloseMs = CrashDiagnostics::nowMonotonicMs();
        bool const sbPurged = CrashDiagnostics::recentCrashLinesForPid(sbPid, afterCloseMs).isEmpty()
            && CrashDiagnostics::recentCrashLinesForPid(0, afterCloseMs).isEmpty();

        h.step(QStringLiteral("11d.sandboxed-crash-no-cross-tab-bleed"),
            sbPrivate && sbShown && sbSelfOk && shShown && noSandboxedBleed && sbPurged,
            QStringLiteral("private=%1 sbShown=%2 sbSelf=%3 shShown=%4 noBleed=%5 purged=%6")
                .arg(sbPrivate).arg(sbShown).arg(sbSelfOk).arg(shShown).arg(noSandboxedBleed).arg(sbPurged));
    }

    // RAV-148: Forced crashes persist locally with origin-only site, omit site for Sandboxed &
    // Essential tabs, survive restart, enforce 50-record cap, Clear empties log, and corrupt file
    // is moved aside on startup.
    {
        auto* log = CrashLogStore::instance();
        log->flush();
        QString const logFile = log->logPath();
        QString const expectedOrigin = CrashDiagnostics::sanitizeUrlForReport(base);

        // Prior forced normal and Sandboxed crashes (from steps 2, 11, 11d) should already be recorded.
        bool sawNormalOrigin = false;
        bool sawSandboxedPrivate = false;
        bool leakedSandboxUrl = false;
        bool leakedQuery = false;
        QByteArray const rawBefore = [&]() {
            QFile f(logFile);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        }();
        if (rawBefore.contains("sandbox-secret.example") || rawBefore.contains("/private/999")
            || rawBefore.contains("tok=xyz"))
            leakedSandboxUrl = true;
        if (rawBefore.contains("?sb=1") || rawBefore.contains("?shared=1") || rawBefore.contains("/crash-page"))
            leakedQuery = true;
        for (CrashLogEntry const& e : log->entries()) {
            if (e.site == expectedOrigin && !e.ravelVersion.isEmpty() && !e.engineVersion.isEmpty() && !e.timestampIso.isEmpty())
                sawNormalOrigin = true;
            if (e.site.isEmpty())
                sawSandboxedPrivate = true;
            // Step 11d's Sandboxed tab loaded http://localhost:<port>/crash-page?sb=1; make sure
            // its recorded entry (identified by its marker line) left site completely empty.
            for (QString const& line : e.engineOutput) {
                if (line.contains(QStringLiteral("sandboxed-only-marker")) && !e.site.isEmpty())
                    leakedSandboxUrl = true;
            }
        }

        // Now crash an Essential tab and verify its site is blank.
        int const essTab = tabs->createTab(base + QStringLiteral("/crash-page?ess=1"), true, -1, true);
        tabs->setTabEssential(essTab, true);
        Harness::pumpMs(50);
        tabs->activateTab(essTab);
        RavelWebViewItem* essView = waitForPage(tabs, essTab, QStringLiteral("crash-page"), 15000);
        bool const essFlagSet = essView && essView->essentialTab();
        int const countBeforeEss = log->count();
        pid_t const essPid = essView ? static_cast<pid_t>(essView->webContentPid()) : 0;
        if (essPid > 1)
            ::kill(essPid, SIGKILL);
        bool const essCrashed = essFlagSet && essPid > 1 && Harness::pumpUntil([&]() {
            return essView && essView->crashed() && log->count() > countBeforeEss;
        }, 10000);
        bool essSiteBlank = false;
        if (essCrashed && !log->entries().isEmpty())
            essSiteBlank = log->entries().first().site.isEmpty();
        tabs->setTabEssential(essTab, false);
        tabs->closeTab(essTab);
        Harness::pumpMs(100);

        auto runProbe = [&]() -> QJsonObject {
            QProcess probe;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("RAVEL_TEST_SANDBOX"), QStringLiteral("1"));
            env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
            env.remove(QStringLiteral("DISPLAY"));
            env.remove(QStringLiteral("WAYLAND_DISPLAY"));
            probe.setProcessEnvironment(env);
            probe.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--verify-crash-log-probe") });
            if (!probe.waitForFinished(10000) || probe.exitCode() != 0)
                return {};
            QJsonDocument const doc = QJsonDocument::fromJson(probe.readAllStandardOutput().trimmed());
            return doc.isObject() ? doc.object() : QJsonObject();
        };

        // Restart probe sees persisted records including blank site on latest Essential crash.
        log->flush();
        QJsonObject const restartObj = runProbe();
        QJsonArray const restartArr = restartObj.value(QStringLiteral("crashes")).toArray();
        bool const survivedRestart = restartObj.value(QStringLiteral("count")).toInt(0) == log->count()
            && !restartArr.isEmpty()
            && !restartArr[0].toObject().contains(QStringLiteral("site"))
            && !restartObj.value(QStringLiteral("corrupt_recovered")).toBool(true);

        // 50-record cap holds.
        int const capTestBase = 55;
        for (int i = 0; i < capTestBase; ++i) {
            log->recordCrash(
                QStringLiteral("ProcessCrash"),
                QStringLiteral("https://cap-%1.example/p?q=1").arg(i),
                { QStringLiteral("VERIFICATION FAILED: cap-%1").arg(i) },
                /*hideSite=*/false);
        }
        log->flush();
        bool const capOk = log->count() == CrashLogStore::kMaxRecords
            && !log->entries().isEmpty()
            && log->entries().first().site == QStringLiteral("https://cap-54.example");

        // Clear empties log in memory and on disk.
        bool const clearOk = log->clear() && log->count() == 0;
        QJsonObject const afterClearObj = runProbe();
        bool const clearPersisted = afterClearObj.value(QStringLiteral("count")).toInt(-1) == 0;

        // Corrupt file is renamed aside and a fresh process starts cleanly.
        {
            QFile cf(logFile);
            if (cf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                cf.write("{corrupt!!!");
                cf.close();
            }
        }
        QJsonObject const corruptObj = runProbe();
        QStringList const corruptFiles = QFileInfo(logFile).absoluteDir().entryList(
            QStringList { QStringLiteral("crash-log.json.corrupt-*") },
            QDir::Files);
        bool const corruptOk = corruptObj.value(QStringLiteral("corrupt_recovered")).toBool(false)
            && corruptObj.value(QStringLiteral("count")).toInt(-1) == 0
            && !corruptFiles.isEmpty()
            && !QFileInfo::exists(logFile);

        h.step(QStringLiteral("11e.crash-log-persists-redacts-caps-corrupt-clear"),
            !rawBefore.isEmpty() && sawNormalOrigin && sawSandboxedPrivate
                && !leakedSandboxUrl && !leakedQuery
                && essCrashed && essSiteBlank && survivedRestart
                && capOk && clearOk && clearPersisted && corruptOk,
            QStringLiteral("file=%1 normal=%2 sbBlank=%3 noLeak=%4/%5 ess=%6/%7 restart=%8 cap=%9 clear=%10/%11 corrupt=%12")
                .arg(!rawBefore.isEmpty()).arg(sawNormalOrigin).arg(sawSandboxedPrivate)
                .arg(!leakedSandboxUrl).arg(!leakedQuery)
                .arg(essCrashed).arg(essSiteBlank).arg(survivedRestart)
                .arg(capOk).arg(clearOk).arg(clearPersisted).arg(corruptOk));
    }

    // Review screenshots for RAV-56 bug 8 (dark-mode popover opacity): the command palette, find
    // bar, history popover and onboarding over a bright page, in dark mode.
    if (QString const popoverDir = qEnvironmentVariable("RAVEL_POPOVER_SHOT_DIR"); !popoverDir.isEmpty()) {
        QDir().mkpath(popoverDir);
        config->setThemeMode(QStringLiteral("dark"));
        tabs->activateTab(tab);
        // Tabs can share a renderer, so ending a stuck or PiP renderer may have taken this page
        // down too: reload it so the popovers sit over the bright page, not a crash card.
        Harness::pumpMs(300);
        if (RavelWebViewItem* first = tabs->webViewForTab(tab); first && first->crashed()) {
            if (QQuickItem* firstCard = shownCard(window, tab))
                pressButton(firstCard, QStringLiteral("pageProblemReloadButton"));
            else
                first->reloadAfterProblem();
        }
        waitForPage(tabs, tab, QStringLiteral("crash-page"), 15000);
        Harness::pumpUntil([&]() { return !shownCard(window, tab); }, 3000);
        Harness::pumpMs(500);
        auto shootPopup = [&](QString const& name, std::function<void()> const& open, std::function<void()> const& close) {
            open();
            Harness::pumpMs(650);
            window->grabWindow().save(QDir(popoverDir).filePath(name + QStringLiteral(".png")));
            close();
            Harness::pumpMs(400);
        };
        QObject* palette = root->findChild<QObject*>(QStringLiteral("commandPalette"));
        QObject* history = root->findChild<QObject*>(QStringLiteral("historyPopover"));
        QObject* onboarding = root->findChild<QObject*>(QStringLiteral("onboardingWizard"));
        QQuickItem* canvas = findItem(window->contentItem(), QStringLiteral("webCanvasFrame"));
        if (palette)
            shootPopup(QStringLiteral("dark-command-palette"), [&] { QMetaObject::invokeMethod(palette, "openPalette"); },
                [&] { QMetaObject::invokeMethod(palette, "close"); });
        if (canvas)
            shootPopup(QStringLiteral("dark-find-bar"), [&] { QMetaObject::invokeMethod(canvas, "openFindBar"); },
                [&] { QMetaObject::invokeMethod(canvas, "closeFindBar", Q_ARG(QVariant, false)); });
        if (history)
            shootPopup(QStringLiteral("dark-history-popover"), [&] { QMetaObject::invokeMethod(history, "openHistory"); },
                [&] { QMetaObject::invokeMethod(history, "close"); });
        if (onboarding)
            shootPopup(QStringLiteral("dark-onboarding"), [&] { OnboardingManager::instance()->openWizard(); },
                [&] { QMetaObject::invokeMethod(onboarding, "close"); });
        std::cout << "ravel-shell: verify-crash: popover screenshots in " << popoverDir.toStdString()
                  << " (palette=" << (palette != nullptr) << " find=" << (canvas != nullptr) << " history=" << (history != nullptr)
                  << " onboarding=" << (onboarding != nullptr) << ")\n";
    }

    h.step(QStringLiteral("12.no-qml-warnings"), qmlWarnings.isEmpty(), QStringLiteral("%1 warning(s)").arg(qmlWarnings.size()));
    for (auto const& w : qmlWarnings)
        std::cerr << "  QML warning: " << w.toString().toStdString() << "\n";

    if (h.failures > 0) {
        std::cerr << "ravel-shell: verify-crash FAILED (" << h.failures << " check(s) failed)\n";
        QCoreApplication::exit(1);
        return;
    }
    std::cout << "ravel-shell: verify-crash OK (crash card, memory card, reload, hang notice, wait, reload of a stuck page, PiP)\n"
              << std::flush;
    QCoreApplication::exit(0);
}

}
