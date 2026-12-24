#include "lifecycle/SmartResumeVerify.h"

#include "config/RavelConfig.h"
#include "engine/RavelWebViewItem.h"
#include "lifecycle/DiscardBlockers.h"
#include "lifecycle/DiscardBridge.h"
#include "lifecycle/DiscardSnapshot.h"
#include "lifecycle/TabLifecycleManager.h"
#include "media/MediaController.h"
#include "media/MprisService.h"
#include "model/TabManager.h"

#include <QColor>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cmath>
#include <functional>
#include <iostream>

namespace Ravel {

namespace {

// ---------------------------------------------------------------------------------------------
// Fixture pages
// ---------------------------------------------------------------------------------------------

constexpr char kResumeStartPage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Smart Resume Start</title></head>"
    "<body><h1>Start</h1><p>The page before the fixture, for the back list.</p></body></html>";

// The Step 3 fixture: a 100 s video, a textarea, a select, a password field, 6000 px tall.
constexpr char kResumePage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Smart Resume Fixture</title>"
    "<style>html,body{margin:0;padding:0;background:#111318;color:#e5e7eb;font:500 16px sans-serif}"
    "main{padding:16px}textarea,select,input{display:block;margin:8px 0}.tall{height:6000px}</style></head>"
    "<body><main><h1>Smart Resume</h1>"
    "<video id=\"v\" src=\"/resume-video.webm\" preload=\"auto\" muted playsinline width=\"320\" height=\"180\"></video>"
    "<form id=\"f\" onsubmit=\"return false\">"
    "<textarea id=\"note\" name=\"note\" rows=\"3\" cols=\"40\"></textarea>"
    "<select id=\"pick\" name=\"pick\"><option value=\"a\">A</option><option value=\"b\">B</option><option value=\"c\">C</option></select>"
    "<input id=\"pw\" name=\"password\" type=\"password\" autocomplete=\"current-password\">"
    "</form><div class=\"tall\"></div></main></body></html>";

// RAV-30 media wake: a video with sound (not muted), big enough for the mini player and PiP.
constexpr char kResumeWakePage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Media Wake Fixture</title>"
    "<style>html,body{margin:0;padding:0;background:#111318;color:#e5e7eb;font:500 16px sans-serif}</style></head>"
    "<body><h1 id=\"h\" style=\"margin:0;padding:12px\">Media wake</h1>"
    "<video id=\"v\" src=\"/resume-wake.webm\" preload=\"auto\" playsinline width=\"640\" height=\"360\"></video>"
    "</body></html>";

// RAV-204: a long page with a video partway down, whose height depends on how wide the window is
// (the wide part goes away in a Picture-in-Picture sized window, the text gets taller). With
// ?inner the page itself doesn't scroll and everything is in a scrolling box, as in many web apps.
constexpr char kPipPlacePage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Picture-in-Picture Place Fixture</title>"
    "<style>html,body{margin:0;padding:0;background:#111318;color:#e5e7eb;font:500 16px sans-serif}"
    ".inner,.inner body{height:100%;overflow:hidden}.inner #box{height:100%;overflow:auto}"
    ".wide{height:2600px}@media (max-width:700px){.wide{display:none}}.tall{height:900px}</style>"
    "<script>if (location.search === '?inner') document.documentElement.className = 'inner';</script></head>"
    "<body><div id=\"box\"><h1 id=\"h\" style=\"margin:0;padding:12px\">Place</h1><div class=\"tall\"></div>"
    "<video id=\"v\" src=\"/resume-wake.webm\" preload=\"auto\" muted playsinline width=\"640\" height=\"360\"></video>"
    "<div class=\"tall\"></div><div class=\"wide\"></div></div></body></html>";

// RAV-161: YouTube-like fixture: autoplays, reads ?t=, pauses if seeked during its first second,
// optionally retries muted autoplay on play() rejection (?fallback=muted), and delays window.onload
// via a slow thumbnail image (just like YouTube's thumbnails/comments finishing after playback).
constexpr char kResumeYouTubePage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>YouTube Wake Fixture</title>"
    "<style>html,body{margin:0;padding:0;background:#111318;color:#e5e7eb;font:500 16px sans-serif}</style></head>"
    "<body><h1 id=\"h\" style=\"margin:0;padding:12px\">YouTube wake fixture</h1>"
    "<video id=\"v\" src=\"/resume-wake.webm\" preload=\"auto\" muted playsinline width=\"640\" height=\"360\"></video>"
    "<img id=\"thumb\" src=\"/resume-slow-thumb.svg\" width=\"16\" height=\"16\" alt=\"\">"
    "<script>"
    "(() => {"
    "  const v = document.getElementById('v');"
    "  const loadPerf = performance.now();"
    "  let initSeeking = false;"
    "  let testSeeking = false;"
    "  const events = [];"
    "  let seekPauses = 0;"
    "  window.__ytEvents = events;"
    "  window.__ytSeekPauses = () => seekPauses;"
    "  window.__ytResetEvents = () => { events.length = 0; seekPauses = 0; };"
    "  window.__ytTestSeek = (sec) => { testSeeking = true; v.currentTime = sec; };"
    "  for (const ev of ['play', 'playing', 'pause', 'seeking', 'seeked']) {"
    "    v.addEventListener(ev, () => {"
    "      events.push({ ev: ev, t: Number(v.currentTime) || 0, paused: Boolean(v.paused), muted: Boolean(v.muted), ms: Math.round(performance.now() - loadPerf) });"
    "    });"
    "  }"
    "  v.addEventListener('seeking', () => {"
    "    if (initSeeking || testSeeking) return;"
    "    if (performance.now() - loadPerf < 1000) {"
    "      seekPauses++;"
    "      v.pause();"
    "    }"
    "  });"
    "  v.addEventListener('seeked', () => { initSeeking = false; testSeeking = false; });"
    "  const params = new URLSearchParams(location.search);"
    "  const rawT = params.get('t') || '';"
    "  const parsedT = parseFloat(rawT.replace(/s$/i, ''));"
    "  const startAt = Number.isFinite(parsedT) && parsedT > 0 ? parsedT : 0;"
    "  const fallbackMuted = params.get('fallback') === 'muted';"
    "  if (params.get('unmuted') === '1') v.muted = false;"
    "  const boot = () => {"
    "    if (startAt > 0 && Math.abs((Number(v.currentTime) || 0) - startAt) > 0.25) {"
    "      initSeeking = true;"
    "      v.currentTime = startAt;"
    "    }"
    "    try {"
    "      const p = v.play();"
    "      if (p && typeof p.catch === 'function') {"
    "        p.catch(() => {"
    "          if (!fallbackMuted) return;"
    "          v.muted = true;"
    "          try { const p2 = v.play(); if (p2 && typeof p2.catch === 'function') p2.catch(() => {}); } catch (_) {}"
    "        });"
    "      }"
    "    } catch (_) {}"
    "  };"
    "  if (v.readyState >= 1) boot();"
    "  else v.addEventListener('loadedmetadata', boot, { once: true });"
    "})();"
    "</script></body></html>";

// RAV-161 review check: an onchange-submit <select> with a slow subresource so a click can land
// before loadFinished without disabling the form-submit guard.
constexpr char kResumeEarlyClickFormPage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Early Click Form</title></head>"
    "<body style=\"min-height:400px;background:#111318;color:#e5e7eb\">"
    "<form id=\"f\" method=\"post\" action=\"/resume-post-result\">"
    "<select id=\"pick\" name=\"pick\" onchange=\"this.form.submit()\">"
    "<option value=\"a\">A</option><option value=\"b\">B</option></select></form>"
    "<img src=\"/resume-slow-thumb.svg\" width=\"16\" height=\"16\" alt=\"\">"
    "</body></html>";

constexpr char kResumePlainPage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Smart Resume Plain</title></head>"
    "<body style=\"background:#0f172a;color:#e2e8f0\"><h1>Plain</h1></body></html>";

constexpr char kResumePostFormPage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Smart Resume Order</title></head>"
    "<body><form id=\"f\" method=\"post\" action=\"/resume-post-result\">"
    "<input name=\"order\" value=\"42\"><button>Order</button></form></body></html>";

constexpr char kResumePostResultPage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Order Received</title></head>"
    "<body><h1>Order 42 received</h1><textarea id=\"reply\" name=\"reply\"></textarea></body></html>";

constexpr char kResumeGetResultPage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Order Page</title></head>"
    "<body><h1>Order page (loaded by address, nothing sent)</h1><textarea id=\"reply\" name=\"reply\"></textarea></body></html>";

// A page that can block its own thread, so it can't answer Ravel's capture in time.
constexpr char kResumeBusyPage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Smart Resume Busy</title></head>"
    "<body><textarea id=\"note\">draft that must not be lost</textarea><script>"
    "window.ravelBusy = (ms) => { const t = performance.now(); while (performance.now() - t < ms) {} };"
    "</script></body></html>";

// A drop zone that puts what the user drops into a file input (the common pattern).
constexpr char kResumeDropPage[] =
    "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>Smart Resume Upload</title></head>"
    "<body><div id=\"zone\" style=\"width:320px;height:120px;border:2px dashed #888\">Drop files here</div>"
    "<form><input id=\"drop\" name=\"drop\" type=\"file\" multiple></form>"
    "<script>"
    "const zone = document.getElementById('zone');"
    "zone.addEventListener('dragover', (e) => e.preventDefault());"
    "zone.addEventListener('drop', (e) => { e.preventDefault(); document.getElementById('drop').files = e.dataTransfer.files; });"
    "</script></body></html>";

QByteArray httpResponse(QByteArray const& status, QByteArray const& contentType, QByteArray const& body, QByteArray const& extraHeaders = {})
{
    return QByteArrayLiteral("HTTP/1.1 ") + status + QByteArrayLiteral("\r\nContent-Type: ") + contentType
        + QByteArrayLiteral("\r\nCache-Control: no-store\r\nConnection: close\r\n") + extraHeaders
        + QByteArrayLiteral("Content-Length: ") + QByteArray::number(static_cast<qulonglong>(body.size()))
        + QByteArrayLiteral("\r\n\r\n") + body;
}

void sendAll(int fd, QByteArray const& data)
{
    qsizetype off = 0;
    while (off < data.size()) {
        ssize_t const n = ::send(fd, data.constData() + off, static_cast<size_t>(data.size() - off), MSG_NOSIGNAL);
        if (n <= 0)
            return;
        off += n;
    }
}

// ---------------------------------------------------------------------------------------------
// Harness
// ---------------------------------------------------------------------------------------------

struct Harness {
    int failures { 0 };
    QString prefix;

    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("%1%2 %3%4")
                                 .arg(prefix, ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"), name,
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
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(5);
        }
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

    static QJsonObject evalJson(RavelWebViewItem* view, QString const& script, int timeoutMs = 3000)
    {
        return QJsonDocument::fromJson(evalJs(view, script, timeoutMs).toUtf8()).object();
    }
};

struct Env {
    QObject* root { nullptr };
    TabManager* tabs { nullptr };
    TabLifecycleManager* lifecycle { nullptr };
};

Env findEnv(QQmlApplicationEngine& engine)
{
    Env env;
    if (engine.rootObjects().isEmpty())
        return env;
    env.root = engine.rootObjects().first();
    env.tabs = env.root->findChild<TabManager*>(QStringLiteral("tabManager"));
    env.lifecycle = TabLifecycleManager::instance();
    return env;
}

RavelWebViewItem* waitForPage(TabManager* tabs, int tabId, QString const& urlPart, int timeoutMs)
{
    RavelWebViewItem* view = nullptr;
    Harness::pumpUntil([&]() {
        view = tabs->webViewForTab(tabId);
        return view && view->webContentPid() > 1 && !view->isLoading() && view->committedUrl().contains(urlPart);
    }, timeoutMs);
    return (view && view->webContentPid() > 1 && view->committedUrl().contains(urlPart)) ? view : nullptr;
}

// The state the fixture checks read back (and that the restore must bring back).
QString const kReadStateJs = QStringLiteral(
    "(() => { const v = document.getElementById('v');"
    " return JSON.stringify({"
    "  t: v ? v.currentTime : -1, paused: v ? v.paused : null, rs: v ? v.readyState : -1, dur: v ? v.duration : -1,"
    "  y: Math.round(window.scrollY || 0),"
    "  note: (document.getElementById('note') || {}).value || '',"
    "  pick: (document.getElementById('pick') || {}).value || '',"
    "  pw: (document.getElementById('pw') || {}).value || '',"
    "  ss: sessionStorage.getItem('ravel-resume'),"
    "  hs: history.state && history.state.ravel ? history.state.ravel : null,"
    "  hl: history.length }); })()");

QString describe(QJsonObject const& o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

bool fixtureVideoReady(RavelWebViewItem* view, int timeoutMs)
{
    return Harness::pumpUntil([&]() {
        QJsonObject const s = Harness::evalJson(view, kReadStateJs, 1000);
        return s.value(QStringLiteral("rs")).toInt(-1) >= 1 && s.value(QStringLiteral("dur")).toDouble(0) > 90.0;
    }, timeoutMs);
}

// Puts the fixture where the checks expect it: video at 83 s, scrolled 2400 px, text and choice.
bool setFixtureState(RavelWebViewItem* view, QString const& note, QString const& pick, bool withSecrets)
{
    view->runJavaScript(QStringLiteral(
        "(() => { const v = document.getElementById('v'); v.pause(); v.currentTime = 83;"
        " window.scrollTo(0, 2400);"
        " document.getElementById('note').value = %1;"
        " document.getElementById('pick').value = %2;"
        " %3 })()")
            .arg(QString::fromUtf8(QJsonDocument(QJsonArray { note }).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                QString::fromUtf8(QJsonDocument(QJsonArray { pick }).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                withSecrets
                    ? QStringLiteral("document.getElementById('pw').value = 'hunter2-secret';"
                                     " sessionStorage.setItem('ravel-resume', 'kept-42');"
                                     " history.replaceState({ ravel: 'state-7' }, '');")
                    : QString()));
    return Harness::pumpUntil([&]() {
        QJsonObject const s = Harness::evalJson(view, kReadStateJs, 1000);
        return std::abs(s.value(QStringLiteral("t")).toDouble(-1) - 83.0) < 0.3
            && std::abs(s.value(QStringLiteral("y")).toInt(-1) - 2400) <= 2;
    }, 6000);
}

bool restoredLike(QJsonObject const& s, QString const& note, QString const& pick)
{
    return std::abs(s.value(QStringLiteral("t")).toDouble(-1) - 83.0) < 0.6
        && std::abs(s.value(QStringLiteral("y")).toInt(-1) - 2400) <= 3
        && s.value(QStringLiteral("note")).toString() == note
        && s.value(QStringLiteral("pick")).toString() == pick;
}

// After `view` emits loadFinished, polls the page until `done` holds; returns ms after the load
// finished (-1 on timeout) and the last state read.
qint64 msUntilRestored(RavelWebViewItem* view, std::function<void()> const& wake, std::function<bool(QJsonObject const&)> const& done,
    QJsonObject& last, int loadTimeoutMs = 15000, int restoreTimeoutMs = 3000)
{
    QElapsedTimer sinceLoad;
    bool loaded = false;
    auto conn = QObject::connect(view, &RavelWebViewItem::loadFinished, view, [&](QString const&) {
        if (!loaded) {
            loaded = true;
            sinceLoad.start();
        }
    });
    wake();
    Harness::pumpUntil([&]() { return loaded; }, loadTimeoutMs);
    QObject::disconnect(conn);
    if (!loaded)
        return -1;
    while (sinceLoad.elapsed() < restoreTimeoutMs) {
        last = Harness::evalJson(view, kReadStateJs, 1000);
        if (done(last))
            return sinceLoad.elapsed();
        Harness::pumpMs(20);
    }
    return -1;
}

void hideAndAgeTab(TabManager* tabs, int tabId, QString const& unloadAfter)
{
    tabs->setTabSleepLevel(tabId, QStringLiteral("unload"), unloadAfter);
    tabs->setTabLastActivatedMsForTesting(tabId, QDateTime::currentMSecsSinceEpoch() - 3LL * 60LL * 1000LL);
}

bool waitDiscardSettled(TabLifecycleManager* lifecycle, TabManager* tabs, int tabId, int timeoutMs)
{
    // The request starts at once; give it the time upstream allows pages to save (1 s) plus capture.
    Harness::pumpMs(100);
    return Harness::pumpUntil([&]() {
        return !lifecycle->isDiscardInFlight(tabId) || tabs->isTabUnloaded(tabId);
    }, timeoutMs);
}

QString yesNo(bool b)
{
    return b ? QStringLiteral("yes") : QStringLiteral("no");
}

QString blockerNames(quint32 b)
{
    return DiscardBlocker::names(b).join(QLatin1Char(','));
}

}

// ---------------------------------------------------------------------------------------------
// ResumeFixtureServer
// ---------------------------------------------------------------------------------------------

ResumeFixtureServer::ResumeFixtureServer()
{
    QFile video(QStringLiteral(":/ravel/verify/resume-fixture.webm"));
    if (video.open(QIODevice::ReadOnly))
        m_video = video.readAll();
    // RAV-30: 640x360 (the player ignores tiny videos), 100 s, one flat colour (~40 KB).
    QFile wake(QStringLiteral(":/ravel/verify/resume-wake.webm"));
    if (wake.open(QIODevice::ReadOnly))
        m_wakeVideo = wake.readAll();
}

ResumeFixtureServer::~ResumeFixtureServer()
{
    stop();
}

bool ResumeFixtureServer::fixtureAvailable()
{
    return QFile::exists(QStringLiteral(":/ravel/verify/resume-fixture.webm"));
}

bool ResumeFixtureServer::start(uint32_t bindHostOrder)
{
    stop();
    if (m_video.isEmpty())
        return false;
    int const fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(bindHostOrder);
    addr.sin_port = 0;
    socklen_t len = sizeof(addr);
    if (::bind(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0
        || ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0
        || ::listen(fd, 16) != 0) {
        ::close(fd);
        return false;
    }
    m_host = bindHostOrder;
    m_listenFd = fd;
    m_port = ntohs(addr.sin_port);
    m_stop.store(false);
    m_thread = std::thread([this]() { runLoop(); });
    return true;
}

void ResumeFixtureServer::stop()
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

QString ResumeFixtureServer::baseUrl() const
{
    in_addr a {};
    a.s_addr = htonl(m_host);
    char buf[INET_ADDRSTRLEN] = {};
    ::inet_ntop(AF_INET, &a, buf, sizeof(buf));
    return QStringLiteral("http://%1:%2").arg(QString::fromLatin1(buf)).arg(m_port);
}

void ResumeFixtureServer::runLoop()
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

void ResumeFixtureServer::handleClient(int fd)
{
    auto closeFd = [](int s) {
        if (s >= 0)
            ::close(s);
    };
    // Read the head, then a body of Content-Length bytes (POST).
    QByteArray req;
    QElapsedTimer t;
    t.start();
    qsizetype headEnd = -1;
    qsizetype contentLength = 0;
    while (t.elapsed() < 3000) {
        pollfd pfd {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        if (::poll(&pfd, 1, 100) <= 0) {
            if (headEnd >= 0)
                break;
            continue;
        }
        char buf[8192];
        ssize_t const n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0)
            break;
        req.append(buf, n);
        if (headEnd < 0 && (headEnd = req.indexOf("\r\n\r\n")) >= 0) {
            for (QByteArray const& line : req.left(headEnd).split('\n')) {
                if (line.toLower().startsWith("content-length:"))
                    contentLength = line.mid(15).trimmed().toLongLong();
            }
        }
        if (headEnd >= 0 && req.size() >= headEnd + 4 + contentLength)
            break;
    }
    if (headEnd < 0) {
        closeFd(fd);
        return;
    }

    QList<QByteArray> const lines = req.left(headEnd).split('\n');
    QList<QByteArray> const requestLine = lines.value(0).trimmed().split(' ');
    QByteArray const method = requestLine.value(0);
    QByteArray path = requestLine.value(1);
    if (qsizetype const q = path.indexOf('?'); q >= 0)
        path = path.left(q);
    QByteArray range;
    for (QByteArray const& line : lines) {
        if (line.toLower().startsWith("range:"))
            range = line.mid(6).trimmed();
    }

    QByteArray const html = QByteArrayLiteral("text/html; charset=utf-8");
    QByteArray resp;
    if (path == "/resume-slow-thumb.svg") {
        // Respond after 650 ms on a detached thread so /resume-wake.webm streams immediately while
        // window.onload finishes after the video has already started (mirroring YouTube's subresources).
        std::thread([fd]() {
            QThread::msleep(650);
            QByteArray const svg = QByteArrayLiteral("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\"><rect width=\"16\" height=\"16\" fill=\"#222\"/></svg>");
            sendAll(fd, httpResponse("200 OK", "image/svg+xml", svg));
            ::close(fd);
        }).detach();
        return;
    } else if (method == "POST" && path == "/resume-post-result") {
        m_posts.fetch_add(1);
        resp = httpResponse("200 OK", html, kResumePostResultPage);
    } else if (path == "/watch") {
        m_watchHits.fetch_add(1);
        resp = httpResponse("200 OK", html, kResumeYouTubePage);
    } else if (path == "/resume-early-click-form") {
        resp = httpResponse("200 OK", html, kResumeEarlyClickFormPage);
    } else if (path == "/resume-start") {
        resp = httpResponse("200 OK", html, kResumeStartPage);
    } else if (path == "/resume-page") {
        resp = httpResponse("200 OK", html, kResumePage);
    } else if (path == "/resume-wake") {
        resp = httpResponse("200 OK", html, kResumeWakePage);
    } else if (path == "/pip-place") {
        resp = httpResponse("200 OK", html, kPipPlacePage);
    } else if (path == "/resume-plain") {
        resp = httpResponse("200 OK", html, kResumePlainPage);
    } else if (path == "/resume-post-form") {
        resp = httpResponse("200 OK", html, kResumePostFormPage);
    } else if (path == "/resume-post-result") {
        resp = httpResponse("200 OK", html, kResumeGetResultPage);
    } else if (path == "/resume-busy") {
        resp = httpResponse("200 OK", html, kResumeBusyPage);
    } else if (path == "/resume-drop") {
        resp = httpResponse("200 OK", html, kResumeDropPage);
    } else if (path == "/resume-video.webm" || (path == "/resume-wake.webm" && !m_wakeVideo.isEmpty())) {
        QByteArray const& video = path == "/resume-video.webm" ? m_video : m_wakeVideo;
        qsizetype const total = video.size();
        qsizetype from = 0;
        qsizetype to = total - 1;
        bool partial = false;
        if (range.startsWith("bytes=")) {
            QList<QByteArray> const parts = range.mid(6).split('-');
            bool okFrom = false;
            qsizetype const f = parts.value(0).toLongLong(&okFrom);
            if (okFrom && f >= 0 && f < total) {
                from = f;
                bool okTo = false;
                qsizetype const e = parts.value(1).toLongLong(&okTo);
                if (okTo && e >= from)
                    to = std::min(e, total - 1);
                partial = true;
            }
        }
        QByteArray const body = video.mid(from, to - from + 1);
        QByteArray const extra = QByteArrayLiteral("Accept-Ranges: bytes\r\n")
            + (partial ? QByteArrayLiteral("Content-Range: bytes ") + QByteArray::number(static_cast<qlonglong>(from)) + '-'
                    + QByteArray::number(static_cast<qlonglong>(to)) + '/' + QByteArray::number(static_cast<qlonglong>(total)) + "\r\n"
                       : QByteArray());
        resp = httpResponse(partial ? "206 Partial Content" : "200 OK", "video/webm", body, extra);
    } else {
        resp = httpResponse("404 Not Found", "text/plain", "not found");
    }
    sendAll(fd, resp);
    closeFd(fd);
}

// ---------------------------------------------------------------------------------------------
// RAV-30: Play and PiP wake a sleeping media tab in another Space (steps 18 and 19)
// ---------------------------------------------------------------------------------------------

namespace {

QString const kWakeStateJs = QStringLiteral(
    "(() => { const v = document.getElementById('v');"
    " return JSON.stringify({ t: v ? v.currentTime : -1, paused: v ? v.paused : null, muted: v ? v.muted : null,"
    "  rs: v ? v.readyState : -1, dur: v ? v.duration : -1,"
    "  pr: window.__ravelPlayResult ? window.__ravelPlayResult.state : '',"
    "  ps: window.__ravelPlayResult ? String(window.__ravelPlayResult.seq) : '',"
    "  from: window.__ravelPlayResult && typeof window.__ravelPlayResult.at === 'number' ? window.__ravelPlayResult.at : -1 }); })()");

struct WakeRead {
    bool playing { false };
    double t { -1.0 };
    QJsonObject state;
};

// Polls the page until its video plays. With `seq` (Ravel's play request), the start position is
// the one the page reported for that request (waiting up to 3 s more for it), so a slow poll
// doesn't count as a late start; without it, or if no report comes, the first position seen.
WakeRead waitUntilPlaying(TabManager* tabs, int tabId, int timeoutMs, quint64 seq = 0)
{
    WakeRead out;
    auto read = [&]() {
        RavelWebViewItem* view = tabs->webViewForTab(tabId);
        if (!view || !view->hasLivePageView())
            return QJsonObject {};
        return Harness::evalJson(view, kWakeStateJs, 800);
    };
    auto reported = [&](QJsonObject const& s) {
        return seq != 0 && s.value(QStringLiteral("ps")).toString() == QString::number(seq)
            && s.value(QStringLiteral("pr")).toString() == QStringLiteral("playing")
            && s.value(QStringLiteral("from")).toDouble(-1.0) >= 0;
    };
    Harness::pumpUntil([&]() {
        QJsonObject const s = read();
        if (s.isEmpty() || s.value(QStringLiteral("paused")).toBool(true))
            return false;
        out.state = s;
        out.playing = true;
        out.t = s.value(QStringLiteral("t")).toDouble(-1.0);
        return true;
    }, timeoutMs);
    if (out.playing && seq != 0) {
        Harness::pumpUntil([&]() {
            QJsonObject const s = read();
            if (!reported(s))
                return false;
            out.state = s;
            out.t = s.value(QStringLiteral("from")).toDouble(-1.0);
            return true;
        }, reported(out.state) ? 0 : 3000);
        if (reported(out.state))
            out.t = out.state.value(QStringLiteral("from")).toDouble(-1.0);
    }
    return out;
}

// Test setup, as a user would: click the page (sticky activation), then play the video. A click
// sent before the page takes input is lost and play() is then refused, so it tries up to 3 times.
WakeRead clickAndPlay(TabManager* tabs, int tabId)
{
    WakeRead r;
    for (int attempt = 0; attempt < 3 && !r.playing; ++attempt) {
        RavelWebViewItem* view = tabs->webViewForTab(tabId);
        if (!view)
            break;
        view->sendSyntheticClickForTesting(40, 20);
        Harness::pumpMs(250 + attempt * 500);
        view->runJavaScript(QStringLiteral("document.getElementById('v').play();"));
        r = waitUntilPlaying(tabs, tabId, 4000);
    }
    return r;
}

bool advancesWhilePlaying(RavelWebViewItem* view, double from)
{
    return Harness::pumpUntil([&]() {
        QJsonObject const s = Harness::evalJson(view, kWakeStateJs, 800);
        return !s.value(QStringLiteral("paused")).toBool(true) && s.value(QStringLiteral("t")).toDouble(-1) > from + 0.3;
    }, 4000);
}

// Seeks the page's video to `at` and pauses it, then lets the mini player see it paused there.
bool parkVideoAt(MediaController* media, RavelWebViewItem* view, int tabId, double at)
{
    view->runJavaScript(QStringLiteral("(() => { const v = document.getElementById('v'); v.pause(); v.currentTime = %1; })()").arg(at, 0, 'f', 3));
    bool const parked = Harness::pumpUntil([&]() {
        QJsonObject const s = Harness::evalJson(view, kWakeStateJs, 800);
        return s.value(QStringLiteral("paused")).toBool(false) && std::abs(s.value(QStringLiteral("t")).toDouble(-1) - at) < 0.2;
    }, 5000);
    media->probeTabNow(tabId);
    bool const seen = Harness::pumpUntil([&]() {
        return media->mediaTabId() == tabId && !media->isPlaying() && std::abs(media->positionSec() - at) < 0.6;
    }, 4000);
    if (!(parked && seen))
        std::cout << "NOTE: parkVideoAt(" << at << ") parked=" << parked << " seen=" << seen << " mediaTab=" << media->mediaTabId()
                  << " playing=" << media->isPlaying() << " pos=" << media->positionSec() << " page="
                  << QJsonDocument(Harness::evalJson(view, kWakeStateJs, 800)).toJson(QJsonDocument::Compact).toStdString() << "\n"
                  << std::flush;
    return parked && seen;
}

QString wakeDetail(MediaController* media, TabManager* tabs, int tabId, WakeRead const& r)
{
    return QStringLiteral("playing=%1 t=%2 resumeState='%3' lifecycle=%4 page=%5")
        .arg(yesNo(r.playing))
        .arg(r.t, 0, 'f', 2)
        .arg(media->resumeState(), tabs->tabLifecycleState(tabId), describe(r.state));
}

}

// `homeBase` and `base` are different sites, so the media tab never shares a renderer process with
// the tab the user looks at (a shared process can't be frozen while it is on screen).
void runMediaWakeChecks(Harness& h, QObject* root, TabManager* tabs, TabLifecycleManager* lifecycle, QString const& homeBase, QString const& base)
{
    auto* media = root ? root->findChild<MediaController*>(QStringLiteral("mediaController")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!media || !config) {
        h.step(QStringLiteral("18.media-wake-bootstrap"), false, QStringLiteral("no media controller"));
        return;
    }
    bool const autoPipBefore = config->mediaAutoPip();
    config->setMediaAutoPip(false);

    QString const personal = tabs->currentWorkspaceId();
    int const home = tabs->createTab(homeBase + QStringLiteral("/resume-plain"), true, -1, true);
    waitForPage(tabs, home, QStringLiteral("/resume-plain"), 15000);
    QString const testSpace = tabs->createWorkspace(QStringLiteral("Wake Test"), QStringLiteral("W"), QColor(QStringLiteral("#7AA2F7")));
    tabs->switchWorkspace(testSpace);
    int const tab = tabs->createTabInWorkspace(testSpace, base + QStringLiteral("/resume-wake"), true);
    RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-wake"), 15000);
    bool const ready = view && Harness::pumpUntil([&]() {
        QJsonObject const s = Harness::evalJson(view, kWakeStateJs, 1000);
        return s.value(QStringLiteral("rs")).toInt(-1) >= 1 && s.value(QStringLiteral("dur")).toDouble(0) > 90.0;
    }, 15000);
    // The user clicks the page once and plays the video (sticky activation, like Erik on YouTube).
    WakeRead const firstPlay = ready ? clickAndPlay(tabs, tab) : WakeRead {};
    media->probeTabNow(tab);
    Harness::pumpUntil([&]() { return !media->isProbeInFlightForTesting(tab); }, 3000);
    media->advanceClockForTesting(MediaController::kMinPlayedMs);
    media->runHoldTickForTesting();
    bool const tracked = Harness::pumpUntil([&]() { return media->mediaTabId() == tab && media->isPlaying(); }, 5000);
    bool const parked = tracked && parkVideoAt(media, view, tab, 83.0);
    tabs->switchWorkspace(personal);
    tabs->activateTab(home);
    Harness::pumpMs(150);
    auto inPersonal = [&]() { return tabs->currentWorkspaceId() == personal && tabs->activeTabId() == home; };
    h.step(QStringLiteral("18a.media-in-another-space"), ready && firstPlay.playing && tracked && parked && inPersonal()
            && media->mediaTabId() == tab,
        QStringLiteral("ready=%1 played=%2 tracked=%3 parked=%4 mediaTab=%5/%6")
            .arg(yesNo(ready), yesNo(firstPlay.playing), yesNo(tracked), yesNo(parked))
            .arg(media->mediaTabId())
            .arg(tab));
    if (!ready || !tracked || !parked) {
        config->setMediaAutoPip(autoPipBefore);
        return;
    }

    // ---- Frozen: Play thaws it and plays on at the saved time, in the background ----
    bool const freezer = lifecycle->freezeAvailable();
    if (freezer) {
        QString const reasonBefore = lifecycle->keptAwakeReason(tab);
        bool const canFreeze = lifecycle->canFreezeTab(tab);
        bool const asked = lifecycle->freezeTabNow(tab);
        bool const frozen = Harness::pumpUntil([&]() { return tabs->tabLifecycleState(tab) == QStringLiteral("frozen"); }, 4000);
        h.step(QStringLiteral("18b.frozen-shows-asleep"), frozen && media->mediaTabId() == tab && media->resumeState() == QStringLiteral("asleep"),
            QStringLiteral("lifecycle=%1 resumeState='%2' canFreeze=%3 asked=%4 keptAwake='%5' audible=%6 playing=%7")
                .arg(tabs->tabLifecycleState(tab), media->resumeState(), yesNo(canFreeze), yesNo(asked), reasonBefore,
                    yesNo(tabs->tabById(tab) && tabs->tabById(tab)->isAudible), yesNo(media->isPlaying())));
        media->play();
        WakeRead const r = waitUntilPlaying(tabs, tab, 6000, media->lastPlaySeqForTesting(tab));
        h.step(QStringLiteral("18c.frozen-play-resumes-at-saved-time"),
            r.playing && std::abs(r.t - 83.0) <= 1.0 && inPersonal() && tabs->tabLifecycleState(tab) != QStringLiteral("frozen"),
            wakeDetail(media, tabs, tab, r));
        bool const advancing = r.playing && advancesWhilePlaying(view, r.t);
        bool const settled = Harness::pumpUntil([&]() { return media->isPlaying() && media->resumeState().isEmpty(); }, 4000);
        h.step(QStringLiteral("18d.frozen-play-keeps-playing-in-the-player"), advancing && settled && media->keepsTabAwake(tab),
            QStringLiteral("advancing=%1 resumeState='%2' keptAwake=%3").arg(yesNo(advancing), media->resumeState(), yesNo(media->keepsTabAwake(tab))));
        // While it plays, the sleep sweep leaves it alone (it is long hidden and set to freeze).
        tabs->setTabSleepLevel(tab, QStringLiteral("freeze"));
        tabs->setTabLastActivatedMsForTesting(tab, QDateTime::currentMSecsSinceEpoch() - 30LL * 60LL * 1000LL);
        lifecycle->runLifecycleSweepNow();
        Harness::pumpMs(300);
        h.step(QStringLiteral("18e.woken-and-playing-is-not-put-back-to-sleep"),
            tabs->tabLifecycleState(tab) != QStringLiteral("frozen") && lifecycle->keptAwakeReason(tab) == QStringLiteral("playing"),
            QStringLiteral("lifecycle=%1 reason='%2'").arg(tabs->tabLifecycleState(tab), lifecycle->keptAwakeReason(tab)));
        media->pause();
        bool const paused = Harness::pumpUntil([&]() {
            return Harness::evalJson(view, kWakeStateJs, 800).value(QStringLiteral("paused")).toBool(false);
        }, 4000);
        // Where it paused (read now: a frozen page can't answer).
        double const pipFrom = Harness::evalJson(view, kWakeStateJs, 800).value(QStringLiteral("t")).toDouble(-1);
        tabs->setTabLastActivatedMsForTesting(tab, QDateTime::currentMSecsSinceEpoch() - 30LL * 60LL * 1000LL);
        lifecycle->runLifecycleSweepNow();
        bool const refrozen = Harness::pumpUntil([&]() { return tabs->tabLifecycleState(tab) == QStringLiteral("frozen"); }, 4000);
        h.step(QStringLiteral("18f.paused-again-normal-rules-apply"), paused && !media->keepsTabAwake(tab) && refrozen,
            QStringLiteral("paused=%1 lifecycle=%2").arg(yesNo(paused), tabs->tabLifecycleState(tab)));

        // ---- PiP on the frozen tab: wakes it and plays inside PiP ----
        bool const pipOpened = media->togglePip() && media->pipActive() && media->pipTabId() == tab;
        WakeRead const pr = waitUntilPlaying(tabs, tab, 6000, media->lastPlaySeqForTesting(tab));
        bool const pipPlaying = Harness::pumpUntil([&]() { return media->pipIsPlaying(); }, 4000);
        h.step(QStringLiteral("18g.frozen-pip-wakes-and-plays-in-pip"),
            pipOpened && pr.playing && pipPlaying && std::abs(pr.t - pipFrom) <= 1.0 && inPersonal(),
            QStringLiteral("pip=%1 from=%2 %3").arg(yesNo(pipOpened)).arg(pipFrom, 0, 'f', 2).arg(wakeDetail(media, tabs, tab, pr)));
        media->pipTogglePlayPause();
        media->exitPip(false);
        Harness::pumpMs(300);
    } else {
        std::cout << "NOTE: no freezer here (backend " << lifecycle->freezeBackend().toStdString()
                  << "), so the frozen media-wake steps 18b-18g were not checked\n"
                  << std::flush;
    }

    // ---- Unloaded with a resume point, sound on: a fresh page wants a click → Tap to resume ----
    bool const parkedAgain = parkVideoAt(media, view, tab, 83.0);
    lifecycle->discardTabNow(tab);
    bool const unloaded = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
    Harness::pumpMs(100);
    h.step(QStringLiteral("18h.unloaded-keeps-player-at-saved-time"),
        parkedAgain && unloaded && media->mediaTabId() == tab && media->resumeState() == QStringLiteral("asleep")
            && std::abs(media->positionSec() - 83.0) < 0.6 && !media->canSeek(),
        QStringLiteral("unloaded=%1 mediaTab=%2 resumeState='%3' pos=%4 canSeek=%5")
            .arg(yesNo(unloaded))
            .arg(media->mediaTabId())
            .arg(media->resumeState())
            .arg(media->positionSec(), 0, 'f', 2)
            .arg(yesNo(media->canSeek())));
    media->play();
    bool const reloaded = Harness::pumpUntil([&]() { return !tabs->isTabUnloaded(tab); }, 2000);
    bool const tapState = Harness::pumpUntil([&]() { return media->resumeState() == QStringLiteral("tap-to-resume"); }, 15000);
    view = tabs->webViewForTab(tab);
    QJsonObject const afterRefuse = view ? Harness::evalJson(view, kWakeStateJs, 1000) : QJsonObject {};
    h.step(QStringLiteral("18i.unloaded-sound-reloads-here-then-says-tap-to-resume"),
        reloaded && tapState && !media->isPlaying() && inPersonal() && !media->keepsTabAwake(tab)
            && std::abs(afterRefuse.value(QStringLiteral("t")).toDouble(-1) - 83.0) <= 1.0
            && afterRefuse.value(QStringLiteral("pr")).toString() == QStringLiteral("refused")
            && media->resumeHint().contains(QStringLiteral("click")),
        QStringLiteral("reloaded=%1 resumeState='%2' hint='%3' page=%4").arg(yesNo(reloaded), media->resumeState(), media->resumeHint(), describe(afterRefuse)));
    media->play();
    bool const openedTab = Harness::pumpUntil([&]() { return tabs->activeTabId() == tab; }, 2000);
    // Once there, the page's old refusal doesn't bring "Tap to resume" back (polls keep running).
    media->probeTabNow(tab);
    Harness::pumpMs(1500);
    h.step(QStringLiteral("18j.tap-to-resume-play-opens-the-tab"),
        openedTab && tabs->currentWorkspaceId() == testSpace && media->resumeState() != QStringLiteral("tap-to-resume"),
        QStringLiteral("active=%1 space=%2 resumeState='%3'").arg(tabs->activeTabId()).arg(tabs->currentWorkspaceId(), media->resumeState()));

    // ---- Unloaded with a resume point, muted in the mini player: Play reloads it and plays at the saved time ----
    // (The user is on the tab now: one click, play, mute it from the mini player, pause at 83 s, leave.)
    view = tabs->webViewForTab(tab);
    WakeRead const replay = clickAndPlay(tabs, tab);
    media->probeTabNow(tab);
    Harness::pumpUntil([&]() { return media->mediaTabId() == tab && media->isPlaying(); }, 4000);
    media->setMuted(true);
    bool const mutedParked = replay.playing && view && parkVideoAt(media, view, tab, 83.0);
    tabs->switchWorkspace(personal);
    tabs->activateTab(home);
    Harness::pumpMs(200);
    lifecycle->discardTabNow(tab);
    bool const unloaded2 = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
    Harness::pumpMs(100);
    media->play();
    WakeRead const ur = waitUntilPlaying(tabs, tab, 15000, media->lastPlaySeqForTesting(tab));
    bool const urSettled = ur.playing && Harness::pumpUntil([&]() { return media->isPlaying() && media->resumeState().isEmpty(); }, 6000);
    h.step(QStringLiteral("18k.unloaded-play-reloads-and-resumes-at-saved-time"),
        mutedParked && unloaded2 && ur.playing && std::abs(ur.t - 83.0) <= 1.0 && urSettled && inPersonal()
            && tabs->activeTabId() == home,
        QStringLiteral("parked=%1 unloaded=%2 settled=%3 %4").arg(yesNo(mutedParked), yesNo(unloaded2), yesNo(urSettled), wakeDetail(media, tabs, tab, ur)));
    // (Paused in the page below: the mini player's own Pause forgets a muted video, as before RAV-30.)

    // ---- PiP on the unloaded tab: reloads it and plays inside PiP at the saved time ----
    view = tabs->webViewForTab(tab);
    bool const pipParked = view && parkVideoAt(media, view, tab, 83.0);
    lifecycle->discardTabNow(tab);
    bool const unloaded3 = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
    Harness::pumpMs(100);
    bool const pipOpened = media->togglePip() && media->pipActive() && media->pipTabId() == tab;
    WakeRead const upr = waitUntilPlaying(tabs, tab, 15000, media->lastPlaySeqForTesting(tab));
    bool const upPlaying = upr.playing && Harness::pumpUntil([&]() { return media->pipIsPlaying() && media->pipResumeState().isEmpty(); }, 6000);
    h.step(QStringLiteral("18l.unloaded-pip-reloads-and-plays-in-pip"),
        pipParked && unloaded3 && pipOpened && upPlaying && std::abs(upr.t - 83.0) <= 1.0 && inPersonal(),
        QStringLiteral("parked=%1 unloaded=%2 pip=%3 %4").arg(yesNo(pipParked), yesNo(unloaded3), yesNo(pipOpened), wakeDetail(media, tabs, tab, upr)));
    media->pipTogglePlayPause();
    media->exitPip(false);
    Harness::pumpMs(300);

    // ---- Closed: nothing left in the player, Play and PiP do nothing ----
    tabs->closeTab(tab);
    Harness::pumpMs(200);
    media->play();
    media->togglePip();
    h.step(QStringLiteral("18m.closed-tab-leaves-no-dead-controls"), media->mediaTabId() != tab && !media->pipActive() && !media->keepsTabAwake(tab),
        QStringLiteral("mediaTab=%1 pip=%2").arg(media->mediaTabId()).arg(yesNo(media->pipActive())));

    // ---- A Sandboxed Space: woken only in its own private view and session ----
    QString const sandboxed = tabs->createWorkspace(QStringLiteral("Wake Sandbox"), QStringLiteral("S"), QColor(QStringLiteral("#F7768E")));
    config->setSpaceLoginsMode(sandboxed, QStringLiteral("sandboxed"));
    config->flushPendingWrites();
    Harness::pumpMs(60);
    tabs->switchWorkspace(sandboxed);
    int const priv = tabs->createTabInWorkspace(sandboxed, base + QStringLiteral("/resume-wake"), true);
    RavelWebViewItem* pview = waitForPage(tabs, priv, QStringLiteral("/resume-wake"), 15000);
    bool const privReady = pview && Harness::pumpUntil([&]() {
        return Harness::evalJson(pview, kWakeStateJs, 1000).value(QStringLiteral("rs")).toInt(-1) >= 1;
    }, 15000);
    WakeRead const pp = privReady ? clickAndPlay(tabs, priv) : WakeRead {};
    media->probeTabNow(priv);
    Harness::pumpUntil([&]() { return !media->isProbeInFlightForTesting(priv); }, 3000);
    media->advanceClockForTesting(MediaController::kMinPlayedMs);
    media->runHoldTickForTesting();
    Harness::pumpUntil([&]() { return media->mediaTabId() == priv && media->isPlaying(); }, 4000);
    media->setMuted(true);
    bool const privParked = pp.playing && parkVideoAt(media, pview, priv, 61.0);
    tabs->switchWorkspace(personal);
    tabs->activateTab(home);
    Harness::pumpMs(150);
    lifecycle->discardTabNow(priv);
    bool const privUnloaded = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(priv); }, 10000);
    Harness::pumpMs(100);
    // MPRIS (desktop widgets, Dynamic Island, media keys over D-Bus) sees no track for it and can't
    // wake or reload it; only Ravel's own player can.
    auto* mpris = root->findChild<MprisService*>(QStringLiteral("mprisService"));
    bool mprisBlind = false;
    QString mprisDetail = QStringLiteral("no mprisService");
    if (mpris) {
        QVariantMap const meta = mpris->metadata();
        mpris->handlePlay();
        mpris->handlePlayPause();
        Harness::pumpMs(400);
        mprisBlind = media->mediaTabId() == priv && media->primaryIsPrivate() && !meta.contains(QStringLiteral("xesam:title"))
            && mpris->playbackStatus() == QStringLiteral("Stopped") && !mpris->canPlay() && tabs->isTabUnloaded(priv);
        mprisDetail = QStringLiteral("private=%1 title='%2' status=%3 canPlay=%4 stillUnloaded=%5")
                          .arg(yesNo(media->primaryIsPrivate()), meta.value(QStringLiteral("xesam:title")).toString(), mpris->playbackStatus(),
                              yesNo(mpris->canPlay()), yesNo(tabs->isTabUnloaded(priv)));
    }
    h.step(QStringLiteral("18o.sandboxed-media-never-reaches-mpris"), privUnloaded && mprisBlind, mprisDetail);
    media->play();
    WakeRead const psr = waitUntilPlaying(tabs, priv, 15000, media->lastPlaySeqForTesting(priv));
    RavelWebViewItem* pviewAfter = tabs->webViewForTab(priv);
    bool const ownView = pviewAfter && pviewAfter->privateSession() && tabs->isTabInSandboxedSpace(priv)
        && tabs->tabById(priv) && tabs->tabById(priv)->workspaceId == sandboxed;
    h.step(QStringLiteral("18n.sandboxed-wakes-in-its-own-private-session"),
        privReady && privParked && privUnloaded && psr.playing && std::abs(psr.t - 61.0) <= 1.0 && ownView && inPersonal(),
        QStringLiteral("ready=%1 parked=%2 unloaded=%3 ownPrivateView=%4 %5")
            .arg(yesNo(privReady), yesNo(privParked), yesNo(privUnloaded), yesNo(ownView), wakeDetail(media, tabs, priv, psr)));
    media->pause();
    tabs->closeTab(priv);
    tabs->deleteWorkspace(sandboxed);
    tabs->deleteWorkspace(testSpace);
    config->setMediaAutoPip(autoPipBefore);
    Harness::pumpMs(200);
}

// RAV-204: when Picture-in-Picture ends, the page is where it was left. Every wait here is for a state
// of the page (its width, its styles, its place), never for a time.
void runPipPlaceChecks(Harness& h, QObject* root, TabManager* tabs, QString const& base)
{
    auto* media = root ? root->findChild<MediaController*>(QStringLiteral("mediaController")) : nullptr;
    auto* config = RavelConfig::instance();
    if (!media || !config) {
        h.step(QStringLiteral("18p.pip-place-bootstrap"), false, QStringLiteral("no media controller"));
        return;
    }
    bool const autoPipBefore = config->mediaAutoPip();
    QString const motionBefore = config->motionMode();
    config->setMediaAutoPip(false);

    // What scrolls: the page itself, or the box in the ?inner variant.
    QString const readJs = QStringLiteral(
        "(() => { const inner = location.search === '?inner', box = document.getElementById('box');"
        " return JSON.stringify({ y: Math.round(inner ? box.scrollTop : window.scrollY), w: window.innerWidth,"
        " rs: document.getElementById('v').readyState, wheels: window.__wheels || 0,"
        " pip: document.documentElement.classList.contains('__ravel_pip_active') }); })()");
    auto scrollJs = [](int y) {
        return QStringLiteral("(location.search === '?inner' ? document.getElementById('box') : window).scrollTo({ top: %1, behavior: 'instant' });").arg(y);
    };

    struct Case {
        QString name;
        QString query;
        QString motion;
        int leftAt;
        int pageScrollsTo; // -1: the page doesn't scroll itself while the video is out
        bool twice;        // out, back and at once out again, before the page has its old size back
    };
    QList<Case> const cases {
        { QStringLiteral("18p.pip-page-is-where-it-was-left"), QString(), QStringLiteral("full"), 3000, -1, false },
        { QStringLiteral("18q.pip-page-is-where-it-was-left-without-animations"), QString(), QStringLiteral("reduced"), 3000, -1, false },
        { QStringLiteral("18r.pip-page-that-scrolled-itself-stays-there"), QString(), QStringLiteral("full"), 3000, 700, false },
        { QStringLiteral("18s.pip-scrolling-box-is-where-it-was-left"), QStringLiteral("?inner"), QStringLiteral("full"), 2900, -1, false },
        { QStringLiteral("18t.pip-twice-in-a-row-keeps-the-place"), QStringLiteral("?inner"), QStringLiteral("reduced"), 2900, -1, true },
        { QStringLiteral("18u.pip-scrolling-box-that-scrolled-itself-stays-there"), QStringLiteral("?inner"), QStringLiteral("full"), 2900, 700, false },
    };
    for (Case const& c : cases) {
        config->setMotionMode(c.motion);
        int const tab = tabs->createTab(base + QStringLiteral("/pip-place") + c.query, true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/pip-place"), 15000);
        QJsonObject s;
        auto until = [&](std::function<bool()> const& ok) {
            return view && Harness::pumpUntil([&]() {
                s = Harness::evalJson(view, readJs, 1000);
                return !s.isEmpty() && ok();
            }, 15000);
        };
        auto y = [&]() { return s.value(QStringLiteral("y")).toInt(-1); };
        auto w = [&]() { return s.value(QStringLiteral("w")).toInt(-1); };
        auto inPip = [&]() { return s.value(QStringLiteral("pip")).toBool(false); };

        bool const ready = until([&]() { return s.value(QStringLiteral("rs")).toInt(-1) >= 1 && w() > 700; });
        int const fullWidth = w();
        if (view)
            view->runJavaScript(QStringLiteral("window.addEventListener('wheel', () => { window.__wheels = (window.__wheels || 0) + 1; }, { passive: true });") + scrollJs(c.leftAt));
        bool const placed = ready && until([&]() { return std::abs(y() - c.leftAt) <= 1; });

        bool out = placed && media->enterPip(tab) && media->pipTabId() == tab
            && until([&]() { return inPip() && w() < 700; });
        if (out && c.twice) {
            media->exitPip(false);
            out = media->enterPip(tab) && until([&]() { return inPip() && w() < 700; });
        }
        // The wheel over the small video must not move the page behind it.
        bool wheeled = false;
        if (out) {
            QPointF const at(view->width() / 2, view->height() / 2);
            QWheelEvent ev(at, view->mapToGlobal(at), QPoint(), QPoint(0, 360), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(view, &ev);
            wheeled = until([&]() { return s.value(QStringLiteral("wheels")).toInt(0) >= 1; });
        }
        if (out && c.pageScrollsTo >= 0) {
            view->runJavaScript(scrollJs(c.pageScrollsTo));
            out = until([&]() { return std::abs(y() - c.pageScrollsTo) <= 1; });
        }
        int const want = c.pageScrollsTo >= 0 ? c.pageScrollsTo : c.leftAt;
        if (media->pipActive())
            media->exitPip(false);
        bool const back = out && until([&]() { return !inPip() && w() == fullWidth; });
        bool const kept = back && until([&]() { return std::abs(y() - want) <= 1; });
        h.step(c.name, ready && placed && out && wheeled && back && kept,
            QStringLiteral("ready=%1 placed=%2 out=%3 wheeled=%4 back=%5 want=%6 page=%7")
                .arg(yesNo(ready), yesNo(placed), yesNo(out), yesNo(wheeled), yesNo(back))
                .arg(want)
                .arg(describe(s)));
        tabs->closeTab(tab);
    }
    config->setMotionMode(motionBefore);
    config->setMediaAutoPip(autoPipBefore);
}

// ---------------------------------------------------------------------------------------------
// --verify-resume
// ---------------------------------------------------------------------------------------------

void runSmartResumeVerify(QQmlApplicationEngine& engine, ResumeFixtureServer const& serverA, QString const& baseB, QString const& baseC)
{
    QString const baseA = serverA.baseUrl();
    Harness h;
    Env const env = findEnv(engine);
    auto* config = RavelConfig::instance();
    if (!env.tabs || !env.lifecycle || !config) {
        h.step(QStringLiteral("bootstrap"), false, QStringLiteral("no tab manager or lifecycle engine"));
        QCoreApplication::exit(1);
        return;
    }
    TabManager* tabs = env.tabs;
    TabLifecycleManager* lifecycle = env.lifecycle;
    // Only Ravel's own requests may unload: no PSI, and no stray sweep during the checks.
    config->setLifecyclePsiDiscard(false);
    config->flushPendingWrites();

    // For working on one part: RAVEL_VERIFY_RESUME_ONLY=pip-place runs only the RAV-204 steps.
    if (qEnvironmentVariable("RAVEL_VERIFY_RESUME_ONLY") == QStringLiteral("pip-place")) {
        waitForPage(tabs, tabs->activeTabId(), QStringLiteral("/resume-start"), 15000);
        runPipPlaceChecks(h, env.root, tabs, baseC);
        QCoreApplication::exit(h.failures == 0 ? 0 : 1);
        return;
    }

    // ---- 1. The fixture, after one earlier page (so there is a back list to restore) ----
    int const tabA = tabs->activeTabId();
    RavelWebViewItem* viewA = waitForPage(tabs, tabA, QStringLiteral("/resume-start"), 15000);
    if (viewA)
        viewA->loadUrl(baseA + QStringLiteral("/resume-page"));
    viewA = viewA ? waitForPage(tabs, tabA, QStringLiteral("/resume-page"), 15000) : nullptr;
    bool const videoReady = viewA && fixtureVideoReady(viewA, 15000);
    h.step(QStringLiteral("1.fixture-loaded"), viewA && videoReady,
        viewA ? describe(Harness::evalJson(viewA, kReadStateJs)) : QStringLiteral("page did not load"));
    if (!viewA || !videoReady) {
        QCoreApplication::exit(1);
        return;
    }

    bool const stateSet = setFixtureState(viewA, QStringLiteral("smart resume draft"), QStringLiteral("c"), /*withSecrets=*/true);
    QJsonObject const before = Harness::evalJson(viewA, kReadStateJs);
    h.step(QStringLiteral("2.fixture-state-set"), stateSet && before.value(QStringLiteral("ss")).toString() == QStringLiteral("kept-42"),
        describe(before));
    pid_t const pidA = static_cast<pid_t>(viewA->webContentPid());

    // ---- 3. Hide it behind a tab of another site, then let the sleep sweep unload it ----
    int const tabB = tabs->createTab(baseB + QStringLiteral("/resume-plain"), true, -1, true);
    RavelWebViewItem* viewB = waitForPage(tabs, tabB, QStringLiteral("/resume-plain"), 15000);
    h.step(QStringLiteral("3.hidden-behind-another-site"), viewB != nullptr && tabs->activeTabId() == tabB);

    hideAndAgeTab(tabs, tabA, QStringLiteral("1m"));
    lifecycle->runLifecycleSweepNow();
    bool const unloaded = Harness::pumpUntil([&]() {
        return tabs->isTabUnloaded(tabA) && tabs->tabLifecycleState(tabA) == QStringLiteral("discarded") && viewA->webContentPid() == 0;
    }, 8000);
    bool const rendererGone = unloaded && Harness::pumpUntil([&]() {
        return !QFileInfo::exists(QStringLiteral("/proc/%1").arg(static_cast<qint64>(pidA)));
    }, 5000);
    h.step(QStringLiteral("4.automatic-unload"), unloaded && rendererGone,
        QStringLiteral("blockers=%1 renderer %2 %3").arg(blockerNames(lifecycle->lastDiscardBlockers(tabA))).arg(pidA).arg(rendererGone ? QStringLiteral("exited") : QStringLiteral("still running")));

    // ---- 5. What was saved ----
    {
        auto const* entry = tabs->tabById(tabA);
        bool media83 = false;
        bool noteSaved = false;
        bool pickSaved = false;
        bool passwordSaved = false;
        bool keptStorage = false;
        bool keptHistory = false;
        double scrollY = -1;
        if (entry && entry->discardSnapshot.has_value()) {
            auto const& snap = *entry->discardSnapshot;
            scrollY = snap.scrollY;
            for (auto const& m : snap.media)
                media83 = media83 || (m.tag == QStringLiteral("video") && std::abs(m.currentTime - 83.0) < 0.3);
            for (auto const& f : snap.fields) {
                noteSaved = noteSaved || (f.id == QStringLiteral("note") && f.value == QStringLiteral("smart resume draft"));
                pickSaved = pickSaved || (f.id == QStringLiteral("pick") && f.value == QStringLiteral("c"));
                passwordSaved = passwordSaved || f.type == QStringLiteral("password") || f.id == QStringLiteral("pw")
                    || f.value.contains(QStringLiteral("hunter2"));
            }
            keptStorage = keptStateHasStorage(snap.kept.get());
            keptHistory = keptStateHasHistory(snap.kept.get());
        }
        h.step(QStringLiteral("5a.snapshot-has-video-scroll-text-choice"), media83 && std::abs(scrollY - 2400.0) <= 2 && noteSaved && pickSaved,
            QStringLiteral("video83=%1 scrollY=%2 note=%3 pick=%4").arg(yesNo(media83)).arg(scrollY).arg(yesNo(noteSaved)).arg(yesNo(pickSaved)));
        h.step(QStringLiteral("5b.password-never-in-snapshot"), !passwordSaved);
        h.step(QStringLiteral("5c.upstream-kept-sessionstorage-and-history"), keptStorage && keptHistory,
            QStringLiteral("storage=%1 history=%2").arg(yesNo(keptStorage)).arg(yesNo(keptHistory)));
    }

    // ---- 6. Back: all four within 1 s of the page loading, paused, sessionStorage kept ----
    {
        QJsonObject last;
        qint64 const ms = msUntilRestored(viewA, [&]() { tabs->activateTab(tabA); },
            [](QJsonObject const& s) { return restoredLike(s, QStringLiteral("smart resume draft"), QStringLiteral("c")); }, last);
        h.step(QStringLiteral("6a.back-within-1s-of-load"), ms >= 0 && ms <= 1000,
            QStringLiteral("%1 ms after load: %2").arg(ms).arg(describe(last)));
        h.step(QStringLiteral("6b.video-paused"), last.value(QStringLiteral("paused")).toBool(false));
        h.step(QStringLiteral("6c.password-not-restored"), last.value(QStringLiteral("pw")).toString().isEmpty());
        h.step(QStringLiteral("6d.sessionstorage-survives"), last.value(QStringLiteral("ss")).toString() == QStringLiteral("kept-42"),
            QStringLiteral("ss=%1").arg(last.value(QStringLiteral("ss")).toString()));
        h.step(QStringLiteral("6e.history-and-state-restored"),
            viewA->lastLoadRestoredKeptState() && viewA->canGoBack() && last.value(QStringLiteral("hs")).toString() == QStringLiteral("state-7"),
            QStringLiteral("fromKept=%1 canGoBack=%2 history.state=%3 length=%4")
                .arg(yesNo(viewA->lastLoadRestoredKeptState()))
                .arg(yesNo(viewA->canGoBack()))
                .arg(last.value(QStringLiteral("hs")).toString())
                .arg(last.value(QStringLiteral("hl")).toInt()));
        // A page that starts playing on its own within the guard is paused again.
        viewA->runJavaScript(QStringLiteral("document.getElementById('v').play();"));
        Harness::pumpMs(400);
        QJsonObject const afterPlay = Harness::evalJson(viewA, kReadStateJs);
        h.step(QStringLiteral("6f.no-autoplay-after-restore"), afterPlay.value(QStringLiteral("paused")).toBool(false),
            describe(afterPlay));
    }

    // ---- 7. Erik's Dec 16 rule (RAV-70): a stale POST result unloads after inactivity and reopens by plain GET ----
    {
        int const tabC = tabs->createTab(baseA + QStringLiteral("/resume-post-form"), true, -1, true);
        RavelWebViewItem* viewC = waitForPage(tabs, tabC, QStringLiteral("/resume-post-form"), 15000);
        if (viewC)
            viewC->runJavaScript(QStringLiteral("document.getElementById('f').submit();"));
        viewC = viewC ? waitForPage(tabs, tabC, QStringLiteral("/resume-post-result"), 15000) : nullptr;
        int const postsBefore = serverA.postCount();
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        hideAndAgeTab(tabs, tabC, QStringLiteral("1m"));
        lifecycle->runLifecycleSweepNow();
        bool const unloaded = viewC && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tabC); }, 8000);
        auto const* entry = tabs->tabById(tabC);
        KeptDiscardState const* kept = entry && entry->discardSnapshot ? entry->discardSnapshot->kept.get() : nullptr;
        bool const noHistory = !keptStateHasHistory(kept);
        QString const why = lifecycle->unloadedReason(tabC);
        tabs->activateTab(tabC);
        RavelWebViewItem* woken = waitForPage(tabs, tabC, QStringLiteral("/resume-post-result"), 15000);
        Harness::pumpMs(400);
        int const postsAfter = serverA.postCount();
        h.step(QStringLiteral("7.post-result-unloads-after-inactivity-never-resends"),
            unloaded && noHistory && why == QString::fromLatin1(TabLifecycleManager::kFormResultInactivityUnloadedReason)
                && woken && postsAfter == postsBefore,
            QStringLiteral("unloaded=%1 historyKept=%2 reason='%3' posts %4 -> %5")
                .arg(yesNo(unloaded), yesNo(!noHistory), why).arg(postsBefore).arg(postsAfter));
        tabs->closeTab(tabC);
    }

    // ---- 8. Files waiting to be uploaded (dropped into the page) block an automatic unload ----
    {
        int const tabD = tabs->createTab(baseC + QStringLiteral("/resume-drop"), true, -1, true);
        RavelWebViewItem* viewD = waitForPage(tabs, tabD, QStringLiteral("/resume-drop"), 15000);
        QString const count = viewD ? Harness::evalJs(viewD, QStringLiteral(
                                          "(() => { const dt = new DataTransfer();"
                                          " dt.items.add(new File(['ravel'], 'dropped.txt', { type: 'text/plain' }));"
                                          " let how = 'drop';"
                                          " try { document.getElementById('zone').dispatchEvent(new DragEvent('drop', { dataTransfer: dt, bubbles: true, cancelable: true })); } catch (e) { how = 'no-dragevent'; }"
                                          " const input = document.getElementById('drop');"
                                          " if (input.files.length === 0) { input.files = dt.files; how = how + '+set'; }"
                                          " return input.files.length + ':' + how; })()"))
                                    : QString();
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        hideAndAgeTab(tabs, tabD, QStringLiteral("1m"));
        lifecycle->runLifecycleSweepNow();
        waitDiscardSettled(lifecycle, tabs, tabD, 5000);
        Harness::pumpMs(300);
        quint32 const b = lifecycle->lastDiscardBlockers(tabD);
        bool const frozenOrNoFreezer = !lifecycle->freezeAvailable() || tabs->tabLifecycleState(tabD) == QStringLiteral("frozen");
        h.step(QStringLiteral("8a.dropped-files-block-auto-unload"),
            viewD && count.startsWith(QStringLiteral("1:")) && !viewD->hasSelectedFiles() && !tabs->isTabUnloaded(tabD)
                && (b & DiscardBlocker::FileSelected) && frozenOrNoFreezer,
            QStringLiteral("files=%1 loaded=%2 state=%3 blockers=%4 retryIn=%5s")
                .arg(count)
                .arg(yesNo(!tabs->isTabUnloaded(tabD)))
                .arg(tabs->tabLifecycleState(tabD), blockerNames(b))
                .arg((lifecycle->discardRetryAfterMs(tabD) - QDateTime::currentMSecsSinceEpoch()) / 1000));
        // The declined tab isn't thawed and asked again at every sweep.
        lifecycle->runLifecycleSweepNow();
        Harness::pumpMs(200);
        h.step(QStringLiteral("8b.declined-unload-waits"), !lifecycle->isDiscardInFlight(tabD) && !tabs->isTabUnloaded(tabD));
        // The user's own "Unload tab" still works.
        lifecycle->discardTabNow(tabD);
        bool const manual = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tabD); }, 6000);
        h.step(QStringLiteral("8c.manual-unload-still-works"), manual);
        tabs->closeTab(tabD);
    }

    // ---- 9. If upstream keeps nothing, the tab stays loaded and frozen ----
    {
        int const tabE = tabs->createTab(baseC + QStringLiteral("/resume-plain"), true, -1, true);
        RavelWebViewItem* viewE = waitForPage(tabs, tabE, QStringLiteral("/resume-plain"), 15000);
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        if (viewE)
            viewE->setRefuseNextKeepStateForTesting(true);
        int const keptBefore = DiscardBridge::keptStateCountForTesting();
        hideAndAgeTab(tabs, tabE, QStringLiteral("1m"));
        lifecycle->runLifecycleSweepNow();
        waitDiscardSettled(lifecycle, tabs, tabE, 5000);
        Harness::pumpMs(300);
        quint32 const b = lifecycle->lastDiscardBlockers(tabE);
        bool const frozenOrNoFreezer = !lifecycle->freezeAvailable() || tabs->tabLifecycleState(tabE) == QStringLiteral("frozen");
        h.step(QStringLiteral("9.keep-state-refused-stays-loaded-and-frozen"),
            viewE && !tabs->isTabUnloaded(tabE) && viewE->webContentPid() > 1 && (b & DiscardBlocker::StateNotKept) && frozenOrNoFreezer
                && DiscardBridge::keptStateCountForTesting() == keptBefore,
            QStringLiteral("loaded=%1 state=%2 freezer=%3 blockers=%4")
                .arg(yesNo(!tabs->isTabUnloaded(tabE)))
                .arg(tabs->tabLifecycleState(tabE), lifecycle->freezeBackend(), blockerNames(b)));
        lifecycle->thawTabNow(tabE);
        tabs->closeTab(tabE);
    }

    // ---- 10. Closing an unloaded tab forgets what upstream kept for it ----
    {
        tabs->activateTab(tabA);
        RavelWebViewItem* view = waitForPage(tabs, tabA, QStringLiteral("/resume-page"), 15000);
        tabs->activateTab(tabB);
        hideAndAgeTab(tabs, tabA, QStringLiteral("1m"));
        lifecycle->runLifecycleSweepNow();
        bool const again = view && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tabA); }, 8000);
        int const keptWhileUnloaded = DiscardBridge::keptStateCountForTesting();
        tabs->closeTab(tabA);
        bool const forgotten = Harness::pumpUntil([&]() { return DiscardBridge::keptStateCountForTesting() < keptWhileUnloaded; }, 3000);
        h.step(QStringLiteral("10.closing-an-unloaded-tab-forgets-its-state"), again && keptWhileUnloaded > 0 && forgotten,
            QStringLiteral("kept %1 -> %2").arg(keptWhileUnloaded).arg(DiscardBridge::keptStateCountForTesting()));
    }

    // ---- 12. Going Back to a form-POST page after a restore never sends the form again ----
    {
        int const tab = tabs->createTab(baseA + QStringLiteral("/resume-post-form"), true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-post-form"), 15000);
        if (view)
            view->runJavaScript(QStringLiteral("document.getElementById('f').submit();"));
        view = view ? waitForPage(tabs, tab, QStringLiteral("/resume-post-result"), 15000) : nullptr;
        if (view)
            view->loadUrl(baseA + QStringLiteral("/resume-plain"));
        view = view ? waitForPage(tabs, tab, QStringLiteral("/resume-plain"), 15000) : nullptr;
        int const postsBefore = serverA.postCount();
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        hideAndAgeTab(tabs, tab, QStringLiteral("1m"));
        lifecycle->runLifecycleSweepNow();
        bool const unloaded = view && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 8000);
        auto const* entry = tabs->tabById(tab);
        KeptDiscardState const* kept = entry && entry->discardSnapshot ? entry->discardSnapshot->kept.get() : nullptr;
        bool const historyKept = keptStateHasHistory(kept);
        int const dropped = keptStateDroppedPostBodies(kept);
        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/resume-plain"), 15000);
        bool const canGoBack = woken && Harness::pumpUntil([&]() { return woken->canGoBack(); }, 3000);
        if (woken)
            woken->runJavaScript(QStringLiteral("history.back();"));
        bool const wentBack = woken && waitForPage(tabs, tab, QStringLiteral("/resume-post-result"), 15000) != nullptr;
        Harness::pumpMs(500);
        int const postsAfter = serverA.postCount();
        h.step(QStringLiteral("12.back-to-a-post-page-after-restore-never-resends"),
            unloaded && historyKept && dropped >= 1 && canGoBack && wentBack && postsAfter == postsBefore,
            QStringLiteral("unloaded=%1 history=%2 droppedPostBodies=%3 back=%4 posts %5 -> %6")
                .arg(yesNo(unloaded), yesNo(historyKept))
                .arg(dropped)
                .arg(yesNo(wentBack))
                .arg(postsBefore)
                .arg(postsAfter));
        tabs->closeTab(tab);
    }

    // ---- 13. A POST result unloaded by hand comes back by address, without sending the form ----
    {
        int const tab = tabs->createTab(baseA + QStringLiteral("/resume-post-form"), true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-post-form"), 15000);
        if (view)
            view->runJavaScript(QStringLiteral("document.getElementById('f').submit();"));
        view = view ? waitForPage(tabs, tab, QStringLiteral("/resume-post-result"), 15000) : nullptr;
        int const postsBefore = serverA.postCount();
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        lifecycle->discardTabNow(tab);
        bool const unloaded = view && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 8000);
        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/resume-post-result"), 15000);
        Harness::pumpMs(500);
        QString const title = woken ? Harness::evalJs(woken, QStringLiteral("document.title")) : QString();
        int const postsAfter = serverA.postCount();
        h.step(QStringLiteral("13.manual-unload-of-post-result-never-resends"),
            unloaded && woken && postsAfter == postsBefore && title == QStringLiteral("Order Page"),
            QStringLiteral("unloaded=%1 title='%2' posts %3 -> %4").arg(yesNo(unloaded), title).arg(postsBefore).arg(postsAfter));
        tabs->closeTab(tab);
    }

    // ---- 13b. Erik's rule: a form result unloads under memory pressure too, comes back by a
    // plain GET of its address (the form is never sent again), and typed text survives ----
    {
        int const tab = tabs->createTab(baseA + QStringLiteral("/resume-post-form"), true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-post-form"), 15000);
        if (view)
            view->runJavaScript(QStringLiteral("document.getElementById('f').submit();"));
        view = view ? waitForPage(tabs, tab, QStringLiteral("/resume-post-result"), 15000) : nullptr;
        if (view)
            view->runJavaScript(QStringLiteral("document.getElementById('reply').value = 'unsent reply';"));
        Harness::pumpMs(200);
        int const postsBefore = serverA.postCount();
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        // Before its inactivity unload time (1h), hidden longer than memory pressure's floor:
        // stays loaded without pressure, then unloads when pressure fires.
        hideAndAgeTab(tabs, tab, QStringLiteral("1h"));
        tabs->setTabLastActivatedMsForTesting(tab, QDateTime::currentMSecsSinceEpoch() - 11LL * 60LL * 1000LL);
        lifecycle->runLifecycleSweepNow();
        waitDiscardSettled(lifecycle, tabs, tab, 4000);
        Harness::pumpMs(300);
        bool const keptBeforeDue = view && !tabs->isTabUnloaded(tab)
            && (lifecycle->discardBlockersForTab(tab, DiscardReason::Inactivity) & DiscardBlocker::PostResult);
        h.step(QStringLiteral("13b-1.post-result-waits-before-unload-time"), keptBeforeDue,
            QStringLiteral("loaded=%1 hasPostResult=%2")
                .arg(yesNo(!tabs->isTabUnloaded(tab)),
                    yesNo((lifecycle->discardBlockersForTab(tab, DiscardReason::Inactivity) & DiscardBlocker::PostResult) != 0)));

        // The system is short of memory (6% available): memory pressure may unload it.
        config->setLifecyclePsiDiscard(true);
        config->flushPendingWrites();
        lifecycle->psiMonitor().setSampleProviderForTesting([]() {
            return PressureSample { .someAvg10 = 42.0, .fullAvg10 = 3.0, .memAvailableBytes = 6, .memTotalBytes = 100 };
        });
        int const candidate = lifecycle->selectPsiDiscardCandidate();
        bool const pulsed = lifecycle->psiMonitor().simulateMemoryPressureForTesting(42.0, /*bypassCooldown=*/true);
        bool const unloaded = pulsed && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 8000);
        auto const* entry = tabs->tabById(tab);
        KeptDiscardState const* kept = entry && entry->discardSnapshot ? entry->discardSnapshot->kept.get() : nullptr;
        bool const noHistory = !keptStateHasHistory(kept);
        QString const why = lifecycle->unloadedReason(tab);
        lifecycle->psiMonitor().setSampleProviderForTesting({});
        config->setLifecyclePsiDiscard(false);
        config->flushPendingWrites();
        h.step(QStringLiteral("13b-2.post-result-unloads-under-memory-pressure"),
            candidate == tab && unloaded && noHistory && why == QString::fromLatin1(TabLifecycleManager::kFormResultUnloadedReason),
            QStringLiteral("candidate=%1 (tab %2) unloaded=%3 historyKept=%4 reason='%5'")
                .arg(candidate)
                .arg(tab)
                .arg(yesNo(unloaded), yesNo(!noHistory), why));

        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/resume-post-result"), 15000);
        QJsonObject last;
        bool const typedBack = woken && Harness::pumpUntil([&]() {
            last = Harness::evalJson(woken,
                QStringLiteral("JSON.stringify({ title: document.title, reply: (document.getElementById('reply') || {}).value || '' })"), 1000);
            return last.value(QStringLiteral("reply")).toString() == QStringLiteral("unsent reply");
        }, 4000);
        Harness::pumpMs(300);
        int const postsAfter = serverA.postCount();
        QString const title = last.value(QStringLiteral("title")).toString();
        h.step(QStringLiteral("13b-3.post-result-comes-back-by-get-never-resent"),
            unloaded && woken && postsAfter == postsBefore && title == QStringLiteral("Order Page"),
            QStringLiteral("title='%1' posts %2 -> %3").arg(title).arg(postsBefore).arg(postsAfter));
        h.step(QStringLiteral("13b-4.post-result-typed-text-survives"), typedBack && lifecycle->unloadedReason(tab).isEmpty(),
            QStringLiteral("reply='%1' reason after reload='%2'").arg(last.value(QStringLiteral("reply")).toString(), lifecycle->unloadedReason(tab)));
        tabs->closeTab(tab);
    }

    // ---- 13b-5. The same with text really typed: Qt key events sent to Ravel's own window (never
    // desktop input). The tab either stays loaded under pressure (the page reports unsaved edits) or
    // brings the typed text back ----
    {
        int const tab = tabs->createTab(baseA + QStringLiteral("/resume-post-form"), true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-post-form"), 15000);
        if (view)
            view->runJavaScript(QStringLiteral("document.getElementById('f').submit();"));
        view = view ? waitForPage(tabs, tab, QStringLiteral("/resume-post-result"), 15000) : nullptr;
        QQuickWindow* win = view ? view->window() : nullptr;
        QString const typedText = QStringLiteral("typed reply");
        QString typed;
        if (view && win) {
            win->requestActivate();
            view->forceActiveFocus();
            Harness::pumpMs(100);
            // Click into the field, as a user would.
            QJsonObject const box = Harness::evalJson(view, QStringLiteral(
                "(() => { const b = document.getElementById('reply').getBoundingClientRect();"
                " return JSON.stringify({ x: b.left + b.width / 2, y: b.top + b.height / 2 }); })()"));
            QPointF const scenePt = view->mapToScene(QPointF(box.value(QStringLiteral("x")).toDouble(), box.value(QStringLiteral("y")).toDouble()));
            QPointF const globalPt = win->mapToGlobal(scenePt);
            QMouseEvent press(QEvent::MouseButtonPress, scenePt, globalPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, scenePt, globalPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(win, &press);
            QCoreApplication::sendEvent(win, &release);
            Harness::pumpUntil([&]() {
                return Harness::evalJs(view, QStringLiteral("document.activeElement ? document.activeElement.id : ''"), 500) == QStringLiteral("reply");
            }, 2000);
            for (QChar const ch : typedText) {
                int const key = ch == QLatin1Char(' ') ? int(Qt::Key_Space) : int(Qt::Key_A) + (ch.unicode() - u'a');
                QKeyEvent kp(QEvent::KeyPress, key, Qt::NoModifier, QString(ch));
                QKeyEvent kr(QEvent::KeyRelease, key, Qt::NoModifier, QString(ch));
                QCoreApplication::sendEvent(win, &kp);
                QCoreApplication::sendEvent(win, &kr);
                Harness::pumpMs(15);
            }
            Harness::pumpUntil([&]() {
                typed = Harness::evalJs(view, QStringLiteral("document.getElementById('reply').value"), 500);
                return typed == typedText;
            }, 3000);
        }
        int const postsBefore = serverA.postCount();
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        hideAndAgeTab(tabs, tab, QStringLiteral("1m"));
        tabs->setTabLastActivatedMsForTesting(tab, QDateTime::currentMSecsSinceEpoch() - 11LL * 60LL * 1000LL);
        quint32 const pressureBlockers = lifecycle->discardBlockersForTab(tab, DiscardReason::MemoryPressure);

        config->setLifecyclePsiDiscard(true);
        config->flushPendingWrites();
        lifecycle->psiMonitor().setSampleProviderForTesting([]() {
            return PressureSample { .someAvg10 = 42.0, .fullAvg10 = 3.0, .memAvailableBytes = 6, .memTotalBytes = 100 };
        });
        lifecycle->resetPsiCooldownForTesting();
        int const candidate = lifecycle->selectPsiDiscardCandidate();
        lifecycle->psiMonitor().simulateMemoryPressureForTesting(42.0, /*bypassCooldown=*/true);
        bool const unloaded = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 5000);
        lifecycle->psiMonitor().setSampleProviderForTesting({});
        config->setLifecyclePsiDiscard(false);
        config->flushPendingWrites();

        QString after;
        bool back = false;
        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/resume-post-result"), 15000);
        if (woken) {
            back = Harness::pumpUntil([&]() {
                after = Harness::evalJs(woken, QStringLiteral("(document.getElementById('reply') || {}).value || ''"), 1000);
                return after == typedText;
            }, 4000);
        }
        Harness::pumpMs(300);
        int const postsAfter = serverA.postCount();
        bool const keptForEdits = !unloaded && (pressureBlockers & DiscardBlocker::UserEdits) && candidate != tab;
        bool const unloadedAndBack = unloaded && back && postsAfter == postsBefore;
        h.step(QStringLiteral("13b-5.post-result-really-typed-text-kept-or-back"),
            typed == typedText && (keptForEdits || unloadedAndBack) && back && postsAfter == postsBefore,
            QStringLiteral("typed='%1' %2 blockers=%3 reply after='%4' posts %5 -> %6")
                .arg(typed, unloaded ? QStringLiteral("unloaded under pressure") : QStringLiteral("kept loaded under pressure"),
                    blockerNames(pressureBlockers), after)
                .arg(postsBefore)
                .arg(postsAfter));
        tabs->closeTab(tab);
    }

    // ---- 14. "Unload tab" still works when upstream keeps nothing: Ravel's own snapshot only ----
    {
        int const tab = tabs->createTab(baseA + QStringLiteral("/resume-page"), true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-page"), 15000);
        if (view)
            view->runJavaScript(QStringLiteral("document.getElementById('note').value = 'fallback draft'; window.scrollTo(0, 1200);"));
        Harness::pumpMs(200);
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        if (view)
            view->setRefuseNextKeepStateForTesting(true);
        lifecycle->discardTabNow(tab);
        bool const unloaded = view && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 8000);
        auto const* entry = tabs->tabById(tab);
        bool const snapshotOnly = entry && entry->discardSnapshot && entry->discardSnapshot->valid && !entry->discardSnapshot->kept;
        QJsonObject last;
        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/resume-page"), 15000);
        bool const back = woken && Harness::pumpUntil([&]() {
            last = Harness::evalJson(woken, kReadStateJs, 1000);
            return last.value(QStringLiteral("note")).toString() == QStringLiteral("fallback draft")
                && std::abs(last.value(QStringLiteral("y")).toInt(-1) - 1200) <= 3;
        }, 3000);
        h.step(QStringLiteral("14.manual-unload-without-kept-state-uses-ravels-snapshot"), unloaded && snapshotOnly && back,
            QStringLiteral("unloaded=%1 snapshotOnly=%2 restored=%3 %4").arg(yesNo(unloaded), yesNo(snapshotOnly), yesNo(back), describe(last)));
        tabs->closeTab(tab);
    }

    // ---- 15. A hidden start-page tab unloads automatically (nothing to keep, nothing to ask) ----
    {
        int const tab = tabs->createTab(QString(), true);
        Harness::pumpMs(1500);
        bool const loadedBefore = !tabs->isTabUnloaded(tab);
        // The case that matters: the start page in a live page view (before the fix, upstream was
        // never asked for it, and the unload was declined as state-not-kept every 5 minutes).
        RavelWebViewItem* startView = tabs->webViewForTab(tab);
        bool const livePage = startView && startView->hasLivePageView();
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        hideAndAgeTab(tabs, tab, QStringLiteral("1m"));
        lifecycle->runLifecycleSweepNow();
        bool const unloaded = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 6000);
        quint32 const b = lifecycle->lastDiscardBlockers(tab);
        h.step(QStringLiteral("15.start-page-tab-unloads-automatically"),
            loadedBefore && livePage && unloaded && !(b & DiscardBlocker::StateNotKept) && lifecycle->discardRetryAfterMs(tab) == 0,
            QStringLiteral("loadedBefore=%1 livePageView=%2 unloaded=%3 preparation=%4 blockers=%5")
                .arg(yesNo(loadedBefore), yesNo(livePage), yesNo(unloaded))
                .arg(lifecycle->lastDiscardPreparation(tab))
                .arg(blockerNames(b)));
        tabs->closeTab(tab);
    }

    // ---- 16. A page that can't answer the capture in time is not unloaded automatically ----
    {
        int const tab = tabs->createTab(baseC + QStringLiteral("/resume-busy"), true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-busy"), 15000);
        tabs->activateTab(tabB);
        Harness::pumpMs(100);
        hideAndAgeTab(tabs, tab, QStringLiteral("1m"));
        // Its thread is busy for 7 s from now: upstream's save and Ravel's capture both go unanswered.
        if (view)
            view->runJavaScript(QStringLiteral("setTimeout(() => window.ravelBusy(7000), 0);"));
        Harness::pumpMs(300);
        lifecycle->runLifecycleSweepNow();
        waitDiscardSettled(lifecycle, tabs, tab, 6000);
        Harness::pumpMs(200);
        quint32 const b = lifecycle->lastDiscardBlockers(tab);
        int const prep = lifecycle->lastDiscardPreparation(tab);
        bool const unknownState = prep == static_cast<int>(DiscardPreparation::CaptureTimedOut) || prep == static_cast<int>(DiscardPreparation::NotReady);
        h.step(QStringLiteral("16.unanswered-capture-blocks-auto-unload"),
            view && !tabs->isTabUnloaded(tab) && (b & DiscardBlocker::StateNotKept) && unknownState,
            QStringLiteral("loaded=%1 preparation=%2 (%3) blockers=%4")
                .arg(yesNo(!tabs->isTabUnloaded(tab)))
                .arg(prep)
                .arg(prep == static_cast<int>(DiscardPreparation::CaptureTimedOut) ? QStringLiteral("capture timed out")
                        : prep == static_cast<int>(DiscardPreparation::NotReady)     ? QStringLiteral("upstream never said go")
                                                                                     : QStringLiteral("other"))
                .arg(blockerNames(b)));
        lifecycle->thawTabNow(tab);
        Harness::pumpMs(7000);
        tabs->closeTab(tab);
    }

    if (!lifecycle->freezeAvailable()) {
        std::cout << "NOTE: no freezer here (backend " << lifecycle->freezeBackend().toStdString()
                  << "), so the 'frozen' half of steps 8a and 9 was not checked; run with the session bus to check it\n"
                  << std::flush;
    }

    // ---- 17. Restart: video and scroll survive a shell restart, form text doesn't ----
    {
        QTemporaryDir sandbox(QDir::tempPath() + QStringLiteral("/rav-resume-restart-XXXXXX"));
        bool ok = sandbox.isValid();
        QString const dir = sandbox.path();
        for (QString const& sub : { QStringLiteral("config/ravel"), QStringLiteral("state"), QStringLiteral("data"), QStringLiteral("cache"), QStringLiteral("run"), QStringLiteral("home") })
            ok = ok && QDir().mkpath(QDir(dir).filePath(sub));
        QFile::setPermissions(QDir(dir).filePath(QStringLiteral("run")), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        if (QFile cfg(QDir(dir).filePath(QStringLiteral("config/ravel/config.toml"))); ok && cfg.open(QIODevice::WriteOnly))
            cfg.write("# --verify-resume restart sandbox\n[lifecycle]\nenabled = true\npsi_discard = false\n"
                      "[peek]\nopen_external_links_in_peek = false\n"); // its page opens in a tab, not in Mini Ravel

        QProcessEnvironment penv = QProcessEnvironment::systemEnvironment();
        penv.remove(QStringLiteral("RAVEL_NO_SESSION"));
        penv.remove(QStringLiteral("RAVEL_TEST_SANDBOX"));
        penv.insert(QStringLiteral("RAVEL_VERIFY_RESUME_SANDBOX"), dir);
        penv.insert(QStringLiteral("XDG_CONFIG_HOME"), QDir(dir).filePath(QStringLiteral("config")));
        penv.insert(QStringLiteral("XDG_STATE_HOME"), QDir(dir).filePath(QStringLiteral("state")));
        penv.insert(QStringLiteral("XDG_DATA_HOME"), QDir(dir).filePath(QStringLiteral("data")));
        penv.insert(QStringLiteral("XDG_CACHE_HOME"), QDir(dir).filePath(QStringLiteral("cache")));
        penv.insert(QStringLiteral("XDG_RUNTIME_DIR"), QDir(dir).filePath(QStringLiteral("run")));
        penv.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        penv.insert(QStringLiteral("HOME"), QDir(dir).filePath(QStringLiteral("home")));
        penv.insert(QStringLiteral("RAVEL_DOWNLOADS_DIR"), QDir(dir).filePath(QStringLiteral("home")));

        auto runChild = [&](QString const& phase, QStringList extraArgs) -> int {
            QProcess child;
            child.setProcessEnvironment(penv);
            child.setProcessChannelMode(QProcess::MergedChannels);
            QStringList args { QStringLiteral("--verify-resume-restart=%1").arg(phase), QStringLiteral("--verify-resume-fixture=%1").arg(baseA) };
            args += extraArgs;
            // RAVEL_VERIFY_RESUME_CHILD_WRAPPER (e.g. "gdb -batch -ex run -ex bt --args") runs each
            // child under a debugger when this check needs looking into.
            QStringList wrapper = qEnvironmentVariable("RAVEL_VERIFY_RESUME_CHILD_WRAPPER").split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (wrapper.isEmpty()) {
                child.start(QCoreApplication::applicationFilePath(), args);
            } else {
                QString const program = wrapper.takeFirst();
                child.start(program, wrapper + QStringList { QCoreApplication::applicationFilePath() } + args);
            }
            if (!child.waitForStarted(10000))
                return -2;
            QByteArray output;
            Harness::pumpUntil([&]() {
                output += child.readAll();
                return child.state() == QProcess::NotRunning;
            }, 120000);
            if (child.state() != QProcess::NotRunning) {
                child.kill();
                child.waitForFinished(5000);
                std::cerr << "  [" << phase.toStdString() << "] timed out\n";
            }
            output += child.readAll();
            for (QByteArray const& line : output.split('\n')) {
                if (line.contains("PASS") || line.contains("FAIL") || line.contains("restart-"))
                    std::cout << "  [" << phase.toStdString() << "] " << line.toStdString() << "\n";
            }
            std::cout << std::flush;
            // The child's verdict is its last "DONE failures=N" line, not its exit status: the shell's
            // engine reaps its own child processes, so QProcess can't always see how one ended.
            int rc = -1;
            QByteArray const doneMarker = QByteArrayLiteral("restart-") + phase.toUtf8() + QByteArrayLiteral(": DONE failures=");
            if (qsizetype const at = output.lastIndexOf(doneMarker); at >= 0) {
                bool okNum = false;
                int const n = output.mid(at + doneMarker.size()).split('\n').value(0).trimmed().toInt(&okNum);
                if (okNum)
                    rc = n;
            }
            if (rc != 0) {
                QList<QByteArray> const lines = output.split('\n');
                std::cerr << "  [" << phase.toStdString() << "] result " << rc << " (exit status "
                          << (child.exitStatus() == QProcess::CrashExit ? "crash" : "normal") << ", code " << child.exitCode()
                          << "), last output:\n";
                for (qsizetype i = std::max<qsizetype>(0, lines.size() - 60); i < lines.size(); ++i)
                    std::cerr << "  [" << phase.toStdString() << "] | " << lines.at(i).toStdString() << "\n";
            }
            return rc;
        };

        int const saveRc = ok ? runChild(QStringLiteral("save"), { baseA + QStringLiteral("/resume-page") }) : -3;
        QByteArray sessionBytes;
        if (QFile sf(QDir(dir).filePath(QStringLiteral("state/ravel/session.json"))); sf.open(QIODevice::ReadOnly))
            sessionBytes = sf.readAll();
        // Parse the file rather than match its text: RAV-55 writes it compact, older builds indented.
        // A tab must carry a resume point whose media time is the 83 s the save phase seeked to,
        // and the form draft must appear nowhere in the file.
        bool hasResume = false;
        bool time83 = false;
        QJsonParseError parseError {};
        QJsonDocument const sessionDoc = QJsonDocument::fromJson(sessionBytes, &parseError);
        bool const parsed = parseError.error == QJsonParseError::NoError && sessionDoc.isObject();
        for (QJsonValue const& tabValue : sessionDoc.object().value(QStringLiteral("tabs")).toArray()) {
            QJsonObject const resume = tabValue.toObject().value(QStringLiteral("resume")).toObject();
            if (resume.isEmpty())
                continue;
            hasResume = true;
            for (QJsonValue const& mediaValue : resume.value(QStringLiteral("media")).toArray()) {
                double const t = mediaValue.toObject().value(QStringLiteral("time")).toDouble(-1.0);
                if (std::abs(t - 83.0) < 0.3)
                    time83 = true;
            }
        }
        bool const formText = sessionBytes.contains("restart draft text");
        bool const onDisk = parsed && hasResume && time83 && !formText;
        h.step(QStringLiteral("17a.restart-session-json-has-position-not-text"), saveRc == 0 && onDisk,
            QStringLiteral("save rc=%1 parsed=%2 resume=%3 time83=%4 formText=%5")
                .arg(saveRc)
                .arg(yesNo(parsed))
                .arg(yesNo(hasResume))
                .arg(yesNo(time83))
                .arg(yesNo(formText)));
        int const loadRc = saveRc == 0 ? runChild(QStringLiteral("load"), {}) : -3;
        h.step(QStringLiteral("17b.restart-video-and-scroll-back-form-text-not"), loadRc == 0, QStringLiteral("load rc=%1").arg(loadRc));
    }

    // ---- 18. RAV-30: Play and PiP wake a sleeping media tab in another Space ----
    runMediaWakeChecks(h, env.root, tabs, lifecycle, baseA, baseC);
    // ---- 18p-18u. RAV-204: the page is where it was left when Picture-in-Picture ends ----
    runPipPlaceChecks(h, env.root, tabs, baseC);

    // ---- 19. RAV-99: Unload-level Sleep now and bulk sleep preserve smart-resume state ----
    {
        auto runSleepResumeCheck = [&](QString const& stepName, QString const& noteText, QString const& pickVal, bool useBulk) {
            int const tab = tabs->createTab(baseA + QStringLiteral("/resume-start"), true, -1, true);
            RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-start"), 15000);
            if (view)
                view->loadUrl(baseA + QStringLiteral("/resume-page"));
            view = view ? waitForPage(tabs, tab, QStringLiteral("/resume-page"), 15000) : nullptr;
            bool const ready = view && fixtureVideoReady(view, 15000);
            bool const stateSet = ready && setFixtureState(view, noteText, pickVal, /*withSecrets=*/true);
            int const anchor = tabs->createTab(baseA + QStringLiteral("/resume-plain"), true, -1, true);
            waitForPage(tabs, anchor, QStringLiteral("/resume-plain"), 15000);
            tabs->setTabSleepLevel(tab, QStringLiteral("unload"), QStringLiteral("15m"));
            bool sawPrompt = false;
            QMetaObject::Connection promptConn = QObject::connect(tabs, &TabManager::beforeUnloadPromptShown, tabs, [&](int tid) {
                if (tid == tab)
                    sawPrompt = true;
            });
            bool invoked = false;
            int slept = 0;
            if (stateSet) {
                if (useBulk) {
                    slept = lifecycle->sleepHiddenTabsNow();
                    invoked = slept >= 1;
                } else {
                    invoked = lifecycle->sleepTabNow(tab);
                }
            }
            bool const unloaded = invoked && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
            QObject::disconnect(promptConn);
            QJsonObject last;
            qint64 const ms = unloaded
                ? msUntilRestored(view, [&]() { tabs->activateTab(tab); },
                    [&](QJsonObject const& s) { return restoredLike(s, noteText, pickVal); }, last)
                : -1;
            bool const ok = stateSet && invoked && unloaded && !sawPrompt && ms >= 0
                && last.value(QStringLiteral("pw")).toString().isEmpty()
                && last.value(QStringLiteral("ss")).toString() == QStringLiteral("kept-42")
                && view->canGoBack()
                && last.value(QStringLiteral("hs")).toString() == QStringLiteral("state-7")
                && last.value(QStringLiteral("hl")).toInt() >= 2;
            h.step(stepName, ok,
                QStringLiteral("ready=%1 set=%2 slept=%3 unloaded=%4 prompt=%5 ms=%6 back=%7 state=%8")
                    .arg(yesNo(ready), yesNo(stateSet))
                    .arg(slept)
                    .arg(yesNo(unloaded), yesNo(sawPrompt))
                    .arg(ms)
                    .arg(yesNo(view && view->canGoBack()), describe(last)));
            if (tabs->tabById(tab))
                tabs->closeTab(tab);
            if (tabs->tabById(anchor))
                tabs->closeTab(anchor);
        };
        runSleepResumeCheck(
            QStringLiteral("19a.sleep-now-keeps-scroll-history-storage-and-form"),
            QStringLiteral("sleep-now draft"),
            QStringLiteral("b"),
            /*useBulk=*/false);
        runSleepResumeCheck(
            QStringLiteral("19b.bulk-sleep-keeps-smart-resume-and-skips-user-edits"),
            QStringLiteral("bulk draft"),
            QStringLiteral("c"),
            /*useBulk=*/true);
    }

    if (h.failures == 0)
        std::cout << "--verify-resume: all smart resume checks passed\n" << std::flush;
    else
        std::cerr << "--verify-resume: " << h.failures << " check(s) failed\n" << std::flush;
    QCoreApplication::exit(h.failures == 0 ? 0 : 1);
}

// ---------------------------------------------------------------------------------------------
// --verify-resume-restart=save|load
// ---------------------------------------------------------------------------------------------

bool smartResumeRestartSandboxOk(QString* why)
{
    QString const sandbox = qEnvironmentVariable("RAVEL_VERIFY_RESUME_SANDBOX").trimmed();
    QFileInfo const info(sandbox);
    if (sandbox.isEmpty() || !info.isDir() || !info.isAbsolute()) {
        if (why)
            *why = QStringLiteral("RAVEL_VERIFY_RESUME_SANDBOX is not a directory; this mode only runs as a child of --verify-resume");
        return false;
    }
    QString const root = info.canonicalFilePath() + QLatin1Char('/');
    for (char const* var : { "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR", "HOME" }) {
        QString const value = QFileInfo(qEnvironmentVariable(var)).canonicalFilePath();
        if (value.isEmpty() || !(value + QLatin1Char('/')).startsWith(root)) {
            if (why)
                *why = QStringLiteral("%1 is not inside RAVEL_VERIFY_RESUME_SANDBOX").arg(QString::fromLatin1(var));
            return false;
        }
    }
    return true;
}

void runSmartResumeRestartPhase(QQmlApplicationEngine& engine, QString const& phase, QString const& fixtureBase)
{
    Harness h;
    h.prefix = QStringLiteral("restart-%1: ").arg(phase);
    Env const env = findEnv(engine);
    if (!env.tabs || !env.lifecycle) {
        h.step(QStringLiteral("bootstrap"), false);
        QCoreApplication::exit(1);
        return;
    }
    TabManager* tabs = env.tabs;
    QString const pageUrl = fixtureBase + QStringLiteral("/resume-page");

    if (phase == QStringLiteral("save")) {
        int const tab = tabs->activeTabId();
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-page"), 20000);
        bool const ready = view && fixtureVideoReady(view, 15000)
            && setFixtureState(view, QStringLiteral("restart draft text"), QStringLiteral("b"), /*withSecrets=*/false);
        h.step(QStringLiteral("fixture-ready"), ready, view ? describe(Harness::evalJson(view, kReadStateJs)) : QString());
        int const other = tabs->createTab(fixtureBase + QStringLiteral("/resume-plain"), true, -1, true);
        waitForPage(tabs, other, QStringLiteral("/resume-plain"), 15000);
        // "Unload tab" from the menu: the same upstream flow and snapshot.
        env.lifecycle->discardTabNow(tab);
        bool const unloaded = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 8000);
        bool const saved = unloaded && tabs->saveSessionNow();
        h.step(QStringLiteral("unloaded-and-saved"), unloaded && saved);
    } else {
        // The shell restored its session at start-up, as it always does.
        int tab = -1;
        bool const found = Harness::pumpUntil([&]() {
            for (auto const& t : tabs->tabs()) {
                if (t.url == pageUrl)
                    tab = t.id;
            }
            return tab >= 0;
        }, 10000);
        auto const* entry = found ? tabs->tabById(tab) : nullptr;
        bool const hasResume = entry && !entry->isLoaded && entry->discardSnapshot.has_value() && entry->discardSnapshot->fromDisk
            && entry->discardSnapshot->fields.isEmpty();
        h.step(QStringLiteral("session-restored-with-resume-point"), hasResume,
            QStringLiteral("found=%1 loaded=%2").arg(yesNo(found)).arg(yesNo(entry ? entry->isLoaded : false)));
        // A restored tab has no page (often no view) until it's woken: wake it, then time from the
        // moment its page has loaded.
        tabs->activateTab(tab);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-page"), 20000);
        QJsonObject last;
        qint64 ms = -1;
        if (view) {
            QElapsedTimer sinceLoad;
            sinceLoad.start();
            while (sinceLoad.elapsed() < 5000) {
                last = Harness::evalJson(view, kReadStateJs, 1000);
                if (std::abs(last.value(QStringLiteral("t")).toDouble(-1) - 83.0) < 0.6
                    && std::abs(last.value(QStringLiteral("y")).toInt(-1) - 2400) <= 3) {
                    ms = sinceLoad.elapsed();
                    break;
                }
                Harness::pumpMs(20);
            }
            if (ms < 0)
                last = Harness::evalJson(view, kReadStateJs, 1000);
        }
        h.step(QStringLiteral("video-and-scroll-back-after-restart"), ms >= 0 && last.value(QStringLiteral("paused")).toBool(false),
            QStringLiteral("%1 ms after load: %2").arg(ms).arg(describe(last)));
        h.step(QStringLiteral("form-text-not-back-after-restart"),
            ms >= 0 && last.value(QStringLiteral("note")).toString().isEmpty() && last.value(QStringLiteral("pick")).toString() == QStringLiteral("a"),
            QStringLiteral("note='%1' pick=%2").arg(last.value(QStringLiteral("note")).toString(), last.value(QStringLiteral("pick")).toString()));
    }
    std::cout << "restart-" << phase.toStdString() << ": DONE failures=" << h.failures << "\n" << std::flush;
    QCoreApplication::exit(h.failures == 0 ? 0 : 1);
}

// ---------------------------------------------------------------------------------------------
// --verify-resume-live=<url>
// ---------------------------------------------------------------------------------------------

void runSmartResumeLive(QQmlApplicationEngine& engine, QString const& url, double seconds)
{
    Harness h;
    h.prefix = QStringLiteral("live: ");
    Env const env = findEnv(engine);
    if (!env.tabs || !env.lifecycle) {
        h.step(QStringLiteral("bootstrap"), false);
        QCoreApplication::exit(1);
        return;
    }
    TabManager* tabs = env.tabs;
    int const tab = tabs->activeTabId();
    QString const host = QUrl(url).host();
    RavelWebViewItem* view = waitForPage(tabs, tab, host, 45000);
    QString const mediaJs = QStringLiteral(
        "(() => { const v = document.querySelector('video');"
        " return JSON.stringify(v ? { t: v.currentTime, paused: v.paused, rs: v.readyState, dur: v.duration, url: location.href } : { none: true, url: location.href }); })()");
    bool const ready = view && Harness::pumpUntil([&]() {
        QJsonObject const s = Harness::evalJson(view, mediaJs, 1500);
        return s.value(QStringLiteral("rs")).toInt(-1) >= 1 && s.value(QStringLiteral("dur")).toDouble(0) > seconds;
    }, 60000);
    h.step(QStringLiteral("page-and-video-ready"), ready, view ? describe(Harness::evalJson(view, mediaJs)) : QStringLiteral("no page"));
    if (!ready) {
        QCoreApplication::exit(1);
        return;
    }
    view->runJavaScript(QStringLiteral("(() => { const v = document.querySelector('video'); v.pause(); v.currentTime = %1; })()").arg(seconds));
    bool const seeked = Harness::pumpUntil([&]() {
        return std::abs(Harness::evalJson(view, mediaJs, 1500).value(QStringLiteral("t")).toDouble(-1) - seconds) < 1.5;
    }, 20000);
    h.step(QStringLiteral("seeked"), seeked, describe(Harness::evalJson(view, mediaJs)));

    // What the unload will capture, and how long the page takes to answer.
    {
        QElapsedTimer t;
        t.start();
        QString const raw = Harness::evalJs(view, DiscardSnapshot::buildCaptureScript(), 10000);
        DiscardSnapshot const probe = DiscardSnapshot::fromCapturedJson(raw, view->url());
        h.step(QStringLiteral("capture-probe"), probe.valid && probe.primaryMediaSeconds() > seconds - 2.0,
            QStringLiteral("%1 ms, %2 media, primary=%3s, %4 bytes")
                .arg(t.elapsed())
                .arg(probe.media.size())
                .arg(probe.primaryMediaSeconds())
                .arg(raw.size()));
    }

    int const other = tabs->createTab(QStringLiteral("about:blank"), true, -1, true);
    Q_UNUSED(other);
    Harness::pumpMs(500);
    quint32 const blockersBeforeUnload = view->discardBlockers(DiscardReason::UserRequest);
    env.lifecycle->discardTabNow(tab);
    bool const unloaded = Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
    auto const* entry = tabs->tabById(tab);
    QString const resumeUrl = entry && entry->discardSnapshot ? entry->discardSnapshot->resumeUrl() : QString();
    h.step(QStringLiteral("unloaded"), unloaded,
        QStringLiteral("primary=%1s resumeUrl=%2 kept=%3 upstreamBlockers=%4")
            .arg(entry && entry->discardSnapshot ? entry->discardSnapshot->primaryMediaSeconds() : -1)
            .arg(resumeUrl)
            .arg(yesNo(entry && entry->discardSnapshot && entry->discardSnapshot->kept))
            .arg(blockerNames(blockersBeforeUnload)));

    QJsonObject last;
    QElapsedTimer sinceWake;
    sinceWake.start();
    tabs->activateTab(tab);
    bool const back = Harness::pumpUntil([&]() {
        last = Harness::evalJson(view, mediaJs, 1500);
        return std::abs(last.value(QStringLiteral("t")).toDouble(-1) - seconds) < 2.0 && last.value(QStringLiteral("rs")).toInt(-1) >= 1;
    }, 60000);
    Harness::pumpMs(1500);
    last = Harness::evalJson(view, mediaJs, 1500);
    h.step(QStringLiteral("back-at-position-and-paused"),
        back && std::abs(last.value(QStringLiteral("t")).toDouble(-1) - seconds) < 2.5 && last.value(QStringLiteral("paused")).toBool(false),
        QStringLiteral("%1 ms after wake: %2").arg(sinceWake.elapsed()).arg(describe(last)));
    QCoreApplication::exit(h.failures == 0 ? 0 : 1);
}

// ---------------------------------------------------------------------------------------------
// --verify-media-wake (RAV-161): YouTube-like wake checks
// ---------------------------------------------------------------------------------------------

void runMediaWakeVerify(QQmlApplicationEngine& engine, ResumeFixtureServer const& serverA, QString const& baseB)
{
    Harness h;
    h.prefix = QStringLiteral("media-wake: ");
    Env const env = findEnv(engine);
    auto* config = RavelConfig::instance();
    if (!env.tabs || !env.lifecycle || !config) {
        h.step(QStringLiteral("bootstrap"), false, QStringLiteral("no tab manager or lifecycle engine"));
        QCoreApplication::exit(1);
        return;
    }

    TabManager* tabs = env.tabs;
    TabLifecycleManager* lifecycle = env.lifecycle;
    config->setLifecyclePsiDiscard(false);
    config->flushPendingWrites();

#ifdef RAVEL_MEDIA_WAKE_TEST_HOOK
    // Exercise the exact YouTube ?t= resumeUrl() rewrite on the loopback fixture host.
    DiscardSnapshot::setExtraYouTubeHostForTesting(QStringLiteral("127.0.0.1"));
    struct ResetTestHost {
        ~ResetTestHost() { DiscardSnapshot::setExtraYouTubeHostForTesting({}); }
    } resetHost;
#else
    h.step(QStringLiteral("0.test-hook-available"), false, QStringLiteral("built without RAVEL_MEDIA_WAKE_TEST_HOOK"));
    QCoreApplication::exit(1);
    return;
#endif

    QString const baseA = serverA.baseUrl();
    QString const watchUrl = baseA + QStringLiteral("/watch?v=demo");

    auto sendQtClick = [](RavelWebViewItem* view, qreal x, qreal y) -> bool {
        QQuickWindow* win = view ? view->window() : nullptr;
        if (!view || !win)
            return false;
        win->requestActivate();
        view->forceActiveFocus();
        QPointF const scenePt = view->mapToScene(QPointF(x, y));
        QPointF const globalPt = win->mapToGlobal(scenePt);
        QMouseEvent press(QEvent::MouseButtonPress, scenePt, globalPt, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, scenePt, globalPt, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(win, &press);
        QCoreApplication::sendEvent(win, &release);
        return true;
    };

    QString const readYtJs = QStringLiteral(
        "(() => {"
        "  const v = document.getElementById('v');"
        "  const evs = Array.isArray(window.__ytEvents) ? window.__ytEvents : [];"
        "  let plays = 0, pauses = 0, pauseThenPlay = 0, playThenPause = 0;"
        "  let last = '';"
        "  for (const e of evs) {"
        "    if (e.ev === 'play') { plays++; if (last === 'pause') pauseThenPlay++; last = 'play'; }"
        "    else if (e.ev === 'pause') { pauses++; if (last === 'play') playThenPause++; last = 'pause'; }"
        "  }"
        "  return JSON.stringify({"
        "    t: v ? Number(v.currentTime) : -1,"
        "    paused: v ? Boolean(v.paused) : null,"
        "    muted: v ? Boolean(v.muted) : null,"
        "    rs: v ? Number(v.readyState) : -1,"
        "    dur: v ? Number(v.duration) : -1,"
        "    url: location.href,"
        "    plays: plays, pauses: pauses,"
        "    pauseThenPlay: pauseThenPlay, playThenPause: playThenPause,"
        "    seekPauses: typeof window.__ytSeekPauses === 'function' ? window.__ytSeekPauses() : -1,"
        "    events: evs"
        "  });"
        "})()");

    // Keep an anchor tab on 127.0.0.2 so the fixture tab always has its own renderer process.
    int const otherTab = tabs->createTab(baseB + QStringLiteral("/resume-plain"), false, -1, true);
    int const initialTab = tabs->activeTabId();
    if (initialTab >= 0 && initialTab != otherTab)
        tabs->activateTab(otherTab);
    RavelWebViewItem* otherView = waitForPage(tabs, otherTab, QStringLiteral("/resume-plain"), 15000);
    h.step(QStringLiteral("0.anchor-ready"), otherView != nullptr);
    if (!otherView) {
        QCoreApplication::exit(1);
        return;
    }

    auto openAndPositionUrl = [&](QString const& url, double targetSec, bool keepPlaying) -> int {
        int const tab = tabs->createTab(url, true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/watch"), 15000);
        bool const ready = view && Harness::pumpUntil([&]() {
            QJsonObject const s = Harness::evalJson(view, readYtJs, 1000);
            return s.value(QStringLiteral("rs")).toInt(-1) >= 2 && s.value(QStringLiteral("dur")).toDouble(0) > 90.0;
        }, 15000);
        if (!ready)
            return -1;
        // Let initial page startup pass its first second, then position to targetSec cleanly.
        view->runJavaScript(QStringLiteral("window.__ytTestSeek(%1);").arg(targetSec, 0, 'f', 2));
        Harness::pumpUntil([&]() {
            QJsonObject const s = Harness::evalJson(view, readYtJs, 1000);
            return std::abs(s.value(QStringLiteral("t")).toDouble(-1) - targetSec) < 0.8;
        }, 5000);
        if (keepPlaying) {
            view->runJavaScript(QStringLiteral("document.getElementById('v').play();"));
            Harness::pumpUntil([&]() {
                QJsonObject const s = Harness::evalJson(view, readYtJs, 1000);
                return !s.value(QStringLiteral("paused")).toBool(true);
            }, 4000);
        } else {
            view->runJavaScript(QStringLiteral("document.getElementById('v').pause();"));
            Harness::pumpUntil([&]() {
                QJsonObject const s = Harness::evalJson(view, readYtJs, 1000);
                return s.value(QStringLiteral("paused")).toBool(false);
            }, 4000);
        }
        return tab;
    };
    auto openAndPosition = [&](double targetSec, bool keepPlaying) -> int {
        return openAndPositionUrl(watchUrl, targetSec, keepPlaying);
    };

    // ---- Case 1: Frozen tab (playing before freeze) ----
    {
        if (lifecycle->freezeAvailable()) {
            int const hitsAtOpen = serverA.watchHitCount();
            int const tab = openAndPosition(83.7, /*keepPlaying=*/true);
            RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
            double savedBeforeFreeze = -1.0;
            if (view) {
                view->runJavaScript(QStringLiteral("window.__ytResetEvents();"));
                Harness::pumpMs(50);
                savedBeforeFreeze = Harness::evalJson(view, readYtJs, 1000).value(QStringLiteral("t")).toDouble(-1.0);
            }
            tabs->activateTab(otherTab);
            Harness::pumpMs(150);
            bool const asked = tab >= 0 && lifecycle->freezeTabNow(tab);
            bool const frozen = asked && Harness::pumpUntil([&]() {
                return tabs->tabLifecycleState(tab) == QStringLiteral("frozen");
            }, 4000);
            Harness::pumpMs(500);
            int const hitsBeforeWake = serverA.watchHitCount();
            tabs->activateTab(tab);
            Harness::pumpMs(1200);
            int const hitsAfterWake = serverA.watchHitCount();
            QJsonObject const s = view ? Harness::evalJson(view, readYtJs, 1000) : QJsonObject {};
            double const tAfter = s.value(QStringLiteral("t")).toDouble(-1.0);
            bool const playing = !s.value(QStringLiteral("paused")).toBool(true);
            bool const oneTotalLoad = (hitsBeforeWake - hitsAtOpen == 1) && (hitsAfterWake == hitsBeforeWake);
            bool const posOk = savedBeforeFreeze > 0 && tAfter >= savedBeforeFreeze - 2.0 && tAfter <= savedBeforeFreeze + 4.0;
            bool const noFlip = s.value(QStringLiteral("pauses")).toInt(1) == 0
                && s.value(QStringLiteral("pauseThenPlay")).toInt(1) == 0
                && s.value(QStringLiteral("playThenPause")).toInt(1) == 0;
            h.step(QStringLiteral("1.frozen-playing-resumes-without-reload-or-pause"),
                frozen && oneTotalLoad && posOk && playing && noFlip,
                QStringLiteral("frozen=%1 loads=%2+%3 before=%4 after=%5 playing=%6 state=%7")
                    .arg(yesNo(frozen))
                    .arg(hitsBeforeWake - hitsAtOpen)
                    .arg(hitsAfterWake - hitsBeforeWake)
                    .arg(savedBeforeFreeze, 0, 'f', 2)
                    .arg(tAfter, 0, 'f', 2)
                    .arg(yesNo(playing), describe(s)));
            if (tab >= 0)
                tabs->closeTab(tab);

            // Frozen tab (paused before freeze)
            int const pausedHitsAtOpen = serverA.watchHitCount();
            int const pausedTab = openAndPosition(83.7, /*keepPlaying=*/false);
            RavelWebViewItem* pausedView = pausedTab >= 0 ? tabs->webViewForTab(pausedTab) : nullptr;
            double savedPausedBeforeFreeze = -1.0;
            if (pausedView) {
                pausedView->runJavaScript(QStringLiteral("window.__ytResetEvents();"));
                Harness::pumpMs(50);
                savedPausedBeforeFreeze = Harness::evalJson(pausedView, readYtJs, 1000).value(QStringLiteral("t")).toDouble(-1.0);
            }
            tabs->activateTab(otherTab);
            Harness::pumpMs(150);
            bool const askedPaused = pausedTab >= 0 && lifecycle->freezeTabNow(pausedTab);
            bool const frozenPaused = askedPaused && Harness::pumpUntil([&]() {
                return tabs->tabLifecycleState(pausedTab) == QStringLiteral("frozen");
            }, 4000);
            Harness::pumpMs(500);
            int const pausedHitsBeforeWake = serverA.watchHitCount();
            tabs->activateTab(pausedTab);
            Harness::pumpMs(1200);
            int const pausedHitsAfterWake = serverA.watchHitCount();
            QJsonObject const ps = pausedView ? Harness::evalJson(pausedView, readYtJs, 1000) : QJsonObject {};
            double const ptAfter = ps.value(QStringLiteral("t")).toDouble(-1.0);
            bool const stayedPaused = ps.value(QStringLiteral("paused")).toBool(false);
            bool const pausedOneLoad = (pausedHitsBeforeWake - pausedHitsAtOpen == 1) && (pausedHitsAfterWake == pausedHitsBeforeWake);
            bool const pausedPosOk = savedPausedBeforeFreeze > 0 && std::abs(ptAfter - savedPausedBeforeFreeze) <= 2.0;
            bool const pausedNoFlip = ps.value(QStringLiteral("plays")).toInt(1) == 0
                && ps.value(QStringLiteral("pauses")).toInt(1) == 0
                && ps.value(QStringLiteral("pauseThenPlay")).toInt(1) == 0
                && ps.value(QStringLiteral("playThenPause")).toInt(1) == 0;
            h.step(QStringLiteral("1b.frozen-paused-stays-paused-without-reload-or-play"),
                frozenPaused && pausedOneLoad && pausedPosOk && stayedPaused && pausedNoFlip,
                QStringLiteral("frozen=%1 loads=%2+%3 before=%4 after=%5 paused=%6 state=%7")
                    .arg(yesNo(frozenPaused))
                    .arg(pausedHitsBeforeWake - pausedHitsAtOpen)
                    .arg(pausedHitsAfterWake - pausedHitsBeforeWake)
                    .arg(savedPausedBeforeFreeze, 0, 'f', 2)
                    .arg(ptAfter, 0, 'f', 2)
                    .arg(yesNo(stayedPaused), describe(ps)));
            if (pausedTab >= 0)
                tabs->closeTab(pausedTab);
        } else {
            std::cout << "NOTE: no freezer here (backend " << lifecycle->freezeBackend().toStdString()
                      << "), skipping Case 1 frozen check\n" << std::flush;
        }
    }

    // ---- Case 2: Discarded tab whose video was PLAYING ----
    {
        int const tab = openAndPosition(83.7, /*keepPlaying=*/true);
        RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
        double const savedT = view ? Harness::evalJson(view, readYtJs, 1000).value(QStringLiteral("t")).toDouble(-1.0) : -1.0;
        tabs->activateTab(otherTab);
        Harness::pumpMs(150);
        if (tab >= 0)
            lifecycle->discardTabNow(tab);
        bool const unloaded = tab >= 0 && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
        int const hitsBeforeWake = serverA.watchHitCount();
        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/watch"), 15000);
        // Measure position right after loadFinished, then settle 1.2 s to catch any late pause/seek/reload.
        QJsonObject const atLoad = woken ? Harness::evalJson(woken, readYtJs, 1000) : QJsonObject {};
        Harness::pumpMs(1200);
        QJsonObject const afterSettle = woken ? Harness::evalJson(woken, readYtJs, 1000) : QJsonObject {};
        int const hitsAfterWake = serverA.watchHitCount();
        int const wakeLoads = hitsAfterWake - hitsBeforeWake;
        double const tAtLoad = atLoad.value(QStringLiteral("t")).toDouble(-1.0);
        double const tAfter = afterSettle.value(QStringLiteral("t")).toDouble(-1.0);
        bool const playing = !afterSettle.value(QStringLiteral("paused")).toBool(true);
        bool const posOk = savedT > 0 && std::abs(tAtLoad - savedT) <= 2.0 && tAfter >= savedT - 2.0;
        bool const noFlip = afterSettle.value(QStringLiteral("pauses")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("pauseThenPlay")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("playThenPause")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("seekPauses")).toInt(1) == 0;
        h.step(QStringLiteral("2.discarded-playing-resumes-once-and-keeps-playing"),
            unloaded && woken && wakeLoads == 1 && posOk && playing && noFlip,
            QStringLiteral("unloaded=%1 wakeLoads=%2 saved=%3 atLoad=%4 after=%5 playing=%6 state=%7")
                .arg(yesNo(unloaded))
                .arg(wakeLoads)
                .arg(savedT, 0, 'f', 2)
                .arg(tAtLoad, 0, 'f', 2)
                .arg(tAfter, 0, 'f', 2)
                .arg(yesNo(playing), describe(afterSettle)));
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    // ---- Case 3: Discarded tab whose video was PAUSED ----
    {
        int const tab = openAndPosition(83.7, /*keepPlaying=*/false);
        RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
        double const savedT = view ? Harness::evalJson(view, readYtJs, 1000).value(QStringLiteral("t")).toDouble(-1.0) : -1.0;
        tabs->activateTab(otherTab);
        Harness::pumpMs(150);
        if (tab >= 0)
            lifecycle->discardTabNow(tab);
        bool const unloaded = tab >= 0 && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
        int const hitsBeforeWake = serverA.watchHitCount();
        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/watch"), 15000);
        Harness::pumpMs(1200);
        QJsonObject const afterSettle = woken ? Harness::evalJson(woken, readYtJs, 1000) : QJsonObject {};
        int const hitsAfterWake = serverA.watchHitCount();
        int const wakeLoads = hitsAfterWake - hitsBeforeWake;
        double const tAfter = afterSettle.value(QStringLiteral("t")).toDouble(-1.0);
        bool const paused = afterSettle.value(QStringLiteral("paused")).toBool(false);
        bool const posOk = savedT > 0 && std::abs(tAfter - savedT) <= 2.0;
        // Must never autoplay and then get paused (zero play/pause flip and zero seek-induced pauses).
        bool const noFlip = afterSettle.value(QStringLiteral("plays")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("pauses")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("pauseThenPlay")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("playThenPause")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("seekPauses")).toInt(1) == 0;
        h.step(QStringLiteral("3.discarded-paused-stays-paused-without-play-pause-flip"),
            unloaded && woken && wakeLoads == 1 && posOk && paused && noFlip,
            QStringLiteral("unloaded=%1 wakeLoads=%2 saved=%3 after=%4 paused=%5 state=%6")
                .arg(yesNo(unloaded))
                .arg(wakeLoads)
                .arg(savedT, 0, 'f', 2)
                .arg(tAfter, 0, 'f', 2)
                .arg(yesNo(paused), describe(afterSettle)));
        // A real user click + play works on the first try.
        bool userPlayOk = false;
        if (woken) {
            woken->sendSyntheticClickForTesting(40, 20);
            Harness::pumpMs(120);
            woken->runJavaScript(QStringLiteral("document.getElementById('v').play();"));
            userPlayOk = Harness::pumpUntil([&]() {
                QJsonObject const s = Harness::evalJson(woken, readYtJs, 800);
                return !s.value(QStringLiteral("paused")).toBool(true);
            }, 3000);
        }
        h.step(QStringLiteral("3b.discarded-paused-user-play-works-first-try"), userPlayOk);
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    // ---- Case 3c: Discarded paused unmuted video whose player retries muted autoplay on play() rejection ----
    {
        QString const fallbackUrl = baseA + QStringLiteral("/watch?v=demo&unmuted=1&fallback=muted");
        int const tab = openAndPositionUrl(fallbackUrl, 83.7, /*keepPlaying=*/false);
        RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
        if (view) {
            view->runJavaScript(QStringLiteral("document.getElementById('v').muted = false;"));
            Harness::pumpMs(60);
        }
        double const savedT = view ? Harness::evalJson(view, readYtJs, 1000).value(QStringLiteral("t")).toDouble(-1.0) : -1.0;
        tabs->activateTab(otherTab);
        Harness::pumpMs(150);
        if (tab >= 0)
            lifecycle->discardTabNow(tab);
        bool const unloaded = tab >= 0 && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
        int const hitsBeforeWake = serverA.watchHitCount();
        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/watch"), 15000);
        Harness::pumpMs(1200);
        QJsonObject const afterSettle = woken ? Harness::evalJson(woken, readYtJs, 1000) : QJsonObject {};
        int const wakeLoads = serverA.watchHitCount() - hitsBeforeWake;
        double const tAfter = afterSettle.value(QStringLiteral("t")).toDouble(-1.0);
        bool const paused = afterSettle.value(QStringLiteral("paused")).toBool(false);
        bool const stayedUnmuted = !afterSettle.value(QStringLiteral("muted")).toBool(true);
        bool const posOk = savedT > 0 && std::abs(tAfter - savedT) <= 2.0;
        bool const noPlays = afterSettle.value(QStringLiteral("plays")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("pauses")).toInt(1) == 0;
        h.step(QStringLiteral("3c.discarded-paused-rejects-muted-autoplay-fallback"),
            unloaded && woken && wakeLoads == 1 && posOk && paused && stayedUnmuted && noPlays,
            QStringLiteral("unloaded=%1 wakeLoads=%2 saved=%3 after=%4 paused=%5 unmuted=%6 state=%7")
                .arg(yesNo(unloaded))
                .arg(wakeLoads)
                .arg(savedT, 0, 'f', 2)
                .arg(tAfter, 0, 'f', 2)
                .arg(yesNo(paused), yesNo(stayedUnmuted), describe(afterSettle)));
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    // ---- Case 3d: Late-added muted preview video stays muted after wake and after a click ----
    {
        QString const fallbackUrl = baseA + QStringLiteral("/watch?v=demo&unmuted=1&fallback=muted");
        int const tab = openAndPositionUrl(fallbackUrl, 83.7, /*keepPlaying=*/false);
        RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
        if (view) {
            view->runJavaScript(QStringLiteral("document.getElementById('v').muted = false;"));
            Harness::pumpMs(60);
        }
        double const savedT = view ? Harness::evalJson(view, readYtJs, 1000).value(QStringLiteral("t")).toDouble(-1.0) : -1.0;
        tabs->activateTab(otherTab);
        Harness::pumpMs(150);
        if (tab >= 0)
            lifecycle->discardTabNow(tab);
        bool const unloaded = tab >= 0 && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
        tabs->activateTab(tab);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/watch"), 15000);
        Harness::pumpMs(300);
        // Add two muted preview videos after load (one appended after primary, one prepended before it)
        // and attempt to autoplay both while the 20s guard is active.
        if (woken) {
            woken->runJavaScript(QStringLiteral(
                "(() => {"
                "  const addPreview = (id, prepend) => {"
                "    const p = document.createElement('video');"
                "    p.id = id;"
                "    p.src = '/resume-video.webm';"
                "    p.preload = 'auto';"
                "    p.muted = true;"
                "    p.setAttribute('muted', '');"
                "    p.playsInline = true;"
                "    if (prepend) document.body.prepend(p); else document.body.appendChild(p);"
                "    try { const pr = p.play(); if (pr && typeof pr.catch === 'function') pr.catch(() => {}); } catch (_) {}"
                "  };"
                "  addPreview('preview', false);"
                "  addPreview('previewTop', true);"
                "})()"));
            Harness::pumpMs(400);
        }
        QString const readPreviewJs = QStringLiteral(
            "(() => {"
            "  const v = document.getElementById('v');"
            "  const p = document.getElementById('preview');"
            "  const pt = document.getElementById('previewTop');"
            "  return JSON.stringify({"
            "    vPaused: v ? Boolean(v.paused) : null, vMuted: v ? Boolean(v.muted) : null, vT: v ? Number(v.currentTime) : -1,"
            "    pMuted: p ? Boolean(p.muted) : null, pPaused: p ? Boolean(p.paused) : null,"
            "    ptMuted: pt ? Boolean(pt.muted) : null, ptPaused: pt ? Boolean(pt.paused) : null"
            "  });"
            "})()");
        QJsonObject const beforeClick = woken ? Harness::evalJson(woken, readPreviewJs, 1000) : QJsonObject {};
        bool const clicked = woken && sendQtClick(woken, 40, 20);
        if (clicked) {
            Harness::pumpMs(80);
            woken->runJavaScript(QStringLiteral(
                "(() => {"
                "  for (const id of ['preview', 'previewTop']) {"
                "    const p = document.getElementById(id);"
                "    if (p) { try { const pr = p.play(); if (pr && typeof pr.catch === 'function') pr.catch(() => {}); } catch (_) {} }"
                "  }"
                "})()"));
            Harness::pumpUntil([&]() {
                QJsonObject const s = Harness::evalJson(woken, readPreviewJs, 800);
                return !s.value(QStringLiteral("pPaused")).toBool(true)
                    && !s.value(QStringLiteral("ptPaused")).toBool(true);
            }, 3000);
        }
        QJsonObject const afterClick = woken ? Harness::evalJson(woken, readPreviewJs, 1000) : QJsonObject {};
        bool const primaryOk = beforeClick.value(QStringLiteral("vPaused")).toBool(false)
            && !beforeClick.value(QStringLiteral("vMuted")).toBool(true)
            && savedT > 0 && std::abs(beforeClick.value(QStringLiteral("vT")).toDouble(-1.0) - savedT) <= 2.0;
        bool const mutedBefore = beforeClick.value(QStringLiteral("pMuted")).toBool(false)
            && beforeClick.value(QStringLiteral("ptMuted")).toBool(false);
        bool const mutedAfter = afterClick.value(QStringLiteral("pMuted")).toBool(false)
            && afterClick.value(QStringLiteral("ptMuted")).toBool(false);
        bool const playedMutedAfter = !afterClick.value(QStringLiteral("pPaused")).toBool(true)
            && !afterClick.value(QStringLiteral("ptPaused")).toBool(true);
        h.step(QStringLiteral("3d.late-added-muted-preview-stays-muted-after-wake-and-click"),
            unloaded && woken && clicked && primaryOk && mutedBefore && mutedAfter && playedMutedAfter,
            QStringLiteral("before=%1 after=%2").arg(describe(beforeClick), describe(afterClick)));
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    // ---- Case 4a: Background wake of a discarded-PLAYING tab restores position PAUSED ----
    {
        int const tab = openAndPosition(83.7, /*keepPlaying=*/true);
        RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
        double const savedT = view ? Harness::evalJson(view, readYtJs, 1000).value(QStringLiteral("t")).toDouble(-1.0) : -1.0;
        tabs->activateTab(otherTab);
        Harness::pumpMs(150);
        if (tab >= 0)
            lifecycle->discardTabNow(tab);
        bool const unloaded = tab >= 0 && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
        int const hitsBeforeWake = serverA.watchHitCount();
        bool const wakeStarted = unloaded && tabs->wakeTabInBackground(tab);
        RavelWebViewItem* woken = wakeStarted ? waitForPage(tabs, tab, QStringLiteral("/watch"), 15000) : nullptr;
        Harness::pumpMs(1200);
        QJsonObject const afterSettle = woken ? Harness::evalJson(woken, readYtJs, 1000) : QJsonObject {};
        int const wakeLoads = serverA.watchHitCount() - hitsBeforeWake;
        double const tAfter = afterSettle.value(QStringLiteral("t")).toDouble(-1.0);
        bool const paused = afterSettle.value(QStringLiteral("paused")).toBool(false);
        bool const stayedBg = tabs->activeTabId() == otherTab;
        bool const posOk = savedT > 0 && std::abs(tAfter - savedT) <= 2.0;
        bool const noPlays = afterSettle.value(QStringLiteral("plays")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("pauses")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("seekPauses")).toInt(1) == 0;
        h.step(QStringLiteral("4a.background-wake-of-playing-tab-restores-paused"),
            unloaded && woken && stayedBg && wakeLoads == 1 && posOk && paused && noPlays,
            QStringLiteral("unloaded=%1 stayedBg=%2 wakeLoads=%3 saved=%4 after=%5 paused=%6 state=%7")
                .arg(yesNo(unloaded), yesNo(stayedBg))
                .arg(wakeLoads)
                .arg(savedT, 0, 'f', 2)
                .arg(tAfter, 0, 'f', 2)
                .arg(yesNo(paused), describe(afterSettle)));
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    // ---- Case 4b: Agent-owned tab discarded while playing restores PAUSED even when woken ----
    {
        int const tab = openAndPosition(83.7, /*keepPlaying=*/true);
        RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
        double const savedT = view ? Harness::evalJson(view, readYtJs, 1000).value(QStringLiteral("t")).toDouble(-1.0) : -1.0;
        if (tab >= 0)
            tabs->setTabAgentOpened(tab, true);
        tabs->activateTab(otherTab);
        Harness::pumpMs(150);
        if (tab >= 0)
            lifecycle->discardTabNow(tab);
        bool const unloaded = tab >= 0 && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
        int const hitsBeforeWake = serverA.watchHitCount();
        bool const wakeStarted = unloaded && tabs->wakeTabInBackground(tab);
        RavelWebViewItem* woken = wakeStarted ? waitForPage(tabs, tab, QStringLiteral("/watch"), 15000) : nullptr;
        Harness::pumpMs(1200);
        QJsonObject const afterSettle = woken ? Harness::evalJson(woken, readYtJs, 1000) : QJsonObject {};
        int const wakeLoads = serverA.watchHitCount() - hitsBeforeWake;
        double const tAfter = afterSettle.value(QStringLiteral("t")).toDouble(-1.0);
        bool const paused = afterSettle.value(QStringLiteral("paused")).toBool(false);
        bool const posOk = savedT > 0 && std::abs(tAfter - savedT) <= 2.0;
        bool const noPlays = afterSettle.value(QStringLiteral("plays")).toInt(1) == 0
            && afterSettle.value(QStringLiteral("pauses")).toInt(1) == 0;
        h.step(QStringLiteral("4b.agent-wake-of-playing-tab-restores-paused"),
            unloaded && woken && wakeLoads == 1 && posOk && paused && noPlays,
            QStringLiteral("unloaded=%1 wakeLoads=%2 saved=%3 after=%4 paused=%5 state=%6")
                .arg(yesNo(unloaded))
                .arg(wakeLoads)
                .arg(savedT, 0, 'f', 2)
                .arg(tAfter, 0, 'f', 2)
                .arg(yesNo(paused), describe(afterSettle)));
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    // ---- Case 5: Early click while woken page loads MUST NOT disable form-submit guard (0 POSTs) ----
    {
        int const tab = tabs->createTab(baseA + QStringLiteral("/resume-early-click-form"), true, -1, true);
        RavelWebViewItem* view = waitForPage(tabs, tab, QStringLiteral("/resume-early-click-form"), 15000);
        if (view) {
            // Change the select value directly (no change event yet, so 0 POSTs before discard).
            view->runJavaScript(QStringLiteral("document.getElementById('pick').value = 'b';"));
            Harness::pumpMs(120);
        }
        int const postsBefore = serverA.postCount();
        tabs->activateTab(otherTab);
        Harness::pumpMs(150);
        if (tab >= 0)
            lifecycle->discardTabNow(tab);
        bool const unloaded = tab >= 0 && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
        bool committed = false;
        bool finished = false;
        bool interactedBeforeLoad = false;
        QMetaObject::Connection c1, c2, c3;
        if (view) {
            c1 = QObject::connect(view, &RavelWebViewItem::navigationCommitted, view, [&](QString const&) { committed = true; });
            c2 = QObject::connect(view, &RavelWebViewItem::loadFinished, view, [&](QString const&) { finished = true; });
            c3 = QObject::connect(view, &RavelWebViewItem::userInteracted, view, [&]() {
                if (!finished)
                    interactedBeforeLoad = true;
            });
        }
        tabs->activateTab(tab);
        // Send a real Qt click to the view right after navigationCommitted and BEFORE loadFinished
        // (while slow thumb is still loading), exercising both RavelWebViewItem::mousePressEvent
        // (m_userInteractedSinceLoadStart) and DOM pointerdown.
        bool clickedBeforeLoad = false;
        Harness::pumpUntil([&]() { return committed || finished; }, 10000);
        if (view && committed && !finished) {
            Harness::pumpMs(80);
            if (!finished)
                clickedBeforeLoad = sendQtClick(view, 180, 180) && !finished;
        }
        Harness::pumpUntil([&]() { return finished; }, 15000);
        QObject::disconnect(c1);
        QObject::disconnect(c2);
        QObject::disconnect(c3);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/resume-early-click-form"), 5000);
        QString pickAfter;
        bool const pickRestored = woken && Harness::pumpUntil([&]() {
            pickAfter = Harness::evalJs(woken, QStringLiteral("(document.getElementById('pick') || {}).value || ''"), 800);
            return pickAfter == QStringLiteral("b");
        }, 4000);
        Harness::pumpMs(800);
        int const postsAfter = serverA.postCount();
        h.step(QStringLiteral("5.early-click-never-disables-onchange-form-submit-guard"),
            unloaded && clickedBeforeLoad && interactedBeforeLoad && woken && pickRestored && postsAfter == postsBefore,
            QStringLiteral("unloaded=%1 clickedBeforeLoad=%2 interacted=%3 pick='%4' posts %5 -> %6")
                .arg(yesNo(unloaded), yesNo(clickedBeforeLoad), yesNo(interactedBeforeLoad), pickAfter)
                .arg(postsBefore)
                .arg(postsAfter));
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    // ---- Case 6: Early user click-to-play on discarded-PAUSED video before loadFinished stays playing ----
    {
        int const tab = openAndPosition(83.7, /*keepPlaying=*/false);
        RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
        tabs->activateTab(otherTab);
        Harness::pumpMs(150);
        if (tab >= 0)
            lifecycle->discardTabNow(tab);
        bool const unloaded = tab >= 0 && Harness::pumpUntil([&]() { return tabs->isTabUnloaded(tab); }, 10000);
        bool committed = false;
        bool finished = false;
        bool interactedBeforeLoad = false;
        QMetaObject::Connection c1, c2, c3;
        if (view) {
            c1 = QObject::connect(view, &RavelWebViewItem::navigationCommitted, view, [&](QString const&) { committed = true; });
            c2 = QObject::connect(view, &RavelWebViewItem::loadFinished, view, [&](QString const&) { finished = true; });
            c3 = QObject::connect(view, &RavelWebViewItem::userInteracted, view, [&]() {
                if (!finished)
                    interactedBeforeLoad = true;
            });
        }
        tabs->activateTab(tab);
        bool clickedBeforeLoad = false;
        Harness::pumpUntil([&]() { return committed || finished; }, 10000);
        if (view && committed && !finished) {
            Harness::pumpUntil([&]() {
                if (finished)
                    return true;
                QJsonObject const s = Harness::evalJson(view, readYtJs, 300);
                if (s.value(QStringLiteral("rs")).toInt(-1) >= 1 && !finished) {
                    clickedBeforeLoad = sendQtClick(view, 40, 20) && !finished;
                    Harness::pumpMs(50);
                    view->runJavaScript(QStringLiteral("document.getElementById('v').play();"));
                    return true;
                }
                return false;
            }, 3000);
        }
        Harness::pumpUntil([&]() { return finished; }, 15000);
        QObject::disconnect(c1);
        QObject::disconnect(c2);
        QObject::disconnect(c3);
        RavelWebViewItem* woken = waitForPage(tabs, tab, QStringLiteral("/watch"), 5000);
        Harness::pumpMs(1000);
        QJsonObject const afterSettle = woken ? Harness::evalJson(woken, readYtJs, 1000) : QJsonObject {};
        bool const playing = !afterSettle.value(QStringLiteral("paused")).toBool(true);
        bool const noPauses = afterSettle.value(QStringLiteral("pauses")).toInt(1) == 0;
        h.step(QStringLiteral("6.early-click-to-play-before-load-finished-stays-playing"),
            unloaded && clickedBeforeLoad && interactedBeforeLoad && woken && playing && noPauses,
            QStringLiteral("unloaded=%1 clickedBeforeLoad=%2 interacted=%3 playing=%4 state=%5")
                .arg(yesNo(unloaded), yesNo(clickedBeforeLoad), yesNo(interactedBeforeLoad), yesNo(playing), describe(afterSettle)));
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    // ---- Case 7: setInitialUrl on an already-navigated live view never triggers a reload ----
    {
        int const tab = openAndPosition(20.0, /*keepPlaying=*/false);
        RavelWebViewItem* view = tab >= 0 ? tabs->webViewForTab(tab) : nullptr;
        int const hitsBefore = serverA.watchHitCount();
        if (view)
            view->setInitialUrl(baseA + QStringLiteral("/watch?v=stale"));
        Harness::pumpMs(600);
        int const hitsAfter = serverA.watchHitCount();
        QString const urlAfter = view ? view->url() : QString();
        h.step(QStringLiteral("7.setInitialUrl-on-live-view-never-reloads"),
            view != nullptr && hitsAfter == hitsBefore && urlAfter.contains(QStringLiteral("v=demo")),
            QStringLiteral("hits %1 -> %2 url='%3'").arg(hitsBefore).arg(hitsAfter).arg(urlAfter));
        if (tab >= 0)
            tabs->closeTab(tab);
    }

    if (h.failures == 0)
        std::cout << "--verify-media-wake: all media wake checks passed\n" << std::flush;
    else
        std::cerr << "--verify-media-wake: " << h.failures << " check(s) failed\n" << std::flush;
    QCoreApplication::exit(h.failures == 0 ? 0 : 1);
}

}
