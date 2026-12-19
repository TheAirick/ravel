// RAV-69: Test-only in-process scroll timing benchmark binary (NOT linked into shipping ravel-shell).
// Runs inside a throwaway HOME/XDG sandbox and private headless Wayland compositor, driving
// in-process QWheelEvent / QKeyEvent directly on RavelWebViewItem without touching host desktop input.

#include "config/RavelConfig.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "engine/WaylandGpu.h"
#include "media/MediaProbeScript.h"

#include <AK/ScopeGuard.h>
#include <AK/Vector.h>
#include <LibMain/Main.h>

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QThread>
#include <QTimer>
#include <QWheelEvent>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

double monotonic_ms()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

void apply_gl_and_qt_env_fallbacks()
{
#if defined(RAVEL_DEFAULT_QT_PLUGIN_PATH)
    if (qEnvironmentVariableIsEmpty("QT_PLUGIN_PATH"))
        qputenv("QT_PLUGIN_PATH", QByteArrayLiteral(RAVEL_DEFAULT_QT_PLUGIN_PATH));
#endif
    QString const glRoot = QStringLiteral("/run/opengl-driver");
    if (QDir(glRoot).exists()) {
        QString const shareDir = glRoot + QStringLiteral("/share");
        if (QDir(shareDir + QStringLiteral("/vulkan/icd.d")).exists()) {
            QByteArray cur = qgetenv("XDG_DATA_DIRS");
            if (!cur.contains(shareDir.toUtf8())) {
                QByteArray next = cur.isEmpty()
                    ? (shareDir.toUtf8() + ":/usr/local/share:/usr/share")
                    : (cur + ":" + shareDir.toUtf8());
                qputenv("XDG_DATA_DIRS", next);
            }
        }
        auto setIfUnset = [](char const* name, QString const& dir) {
            if (QDir(dir).exists() && qEnvironmentVariableIsEmpty(name))
                qputenv(name, dir.toUtf8());
        };
        setIfUnset("LIBVA_DRIVERS_PATH", glRoot + QStringLiteral("/lib/dri"));
        setIfUnset("__EGL_VENDOR_LIBRARY_DIRS", glRoot + QStringLiteral("/share/glvnd/egl_vendor.d"));
        setIfUnset("__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS", glRoot + QStringLiteral("/share/egl/egl_external_platform.d"));
    }
}

struct BenchState {
    QString url;
    QString mode;
    QString outPath;
    int waitAfterLoadMs { 900 };
    int loadTimeoutMs { 28000 };
    int notches { 12 };
    int notchIntervalMs { 65 };
    int tailMs { 600 };
    int wheelAngleDeltaY { -120 };
    int touchpadSteps { 30 };
    int touchpadIntervalMs { 8 };
    int touchpadPixelDeltaY { -10 };
    int touchpadAngleDeltaY { -30 };
    int mediaProbeIntervalMs { 0 };

    QPointer<QQuickWindow> window;
    QPointer<Ravel::RavelWebViewItem> view;
    bool started { false };
    bool finished { false };
    int stepIndex { 0 };
    double benchStartMs { 0.0 };
    double inputStartMs { 0.0 };
    double inputEndMs { 0.0 };

    QJsonArray inputEvents;
    QJsonArray engineFrames;
    QJsonArray injectedMediaProbeMs;
    std::mutex swapsMutex;
    std::vector<double> qtSwaps;

    QTimer loadWatchdog;
    QTimer stepTimer;
    QTimer settleTimer;
    QTimer mediaProbeTimer;
};

void write_result_and_exit(std::shared_ptr<BenchState> const& st, QJsonObject const& pageReport, QString const& error)
{
    if (st->finished)
        return;
    st->finished = true;
    st->loadWatchdog.stop();
    st->stepTimer.stop();
    st->settleTimer.stop();
    st->mediaProbeTimer.stop();

    QJsonObject out;
    out.insert(QStringLiteral("ok"), error.isEmpty());
    if (!error.isEmpty())
        out.insert(QStringLiteral("error"), error);
    out.insert(QStringLiteral("url"), st->url);
    out.insert(QStringLiteral("mode"), st->mode);
    out.insert(QStringLiteral("bench_start_ms"), st->benchStartMs);
    out.insert(QStringLiteral("input_start_ms"), st->inputStartMs);
    out.insert(QStringLiteral("input_end_ms"), st->inputEndMs);
    if (st->view) {
        out.insert(QStringLiteral("presentation_mode"), st->view->presentationMode());
        out.insert(QStringLiteral("view_width"), st->view->width());
        out.insert(QStringLiteral("view_height"), st->view->height());
        out.insert(QStringLiteral("qt_dmabuf_imports"), static_cast<double>(st->view->qtDmaBufImportCount()));
        out.insert(QStringLiteral("qt_dmabuf_cache_hits"), static_cast<double>(st->view->qtDmaBufCacheHitCount()));
    }
    if (st->window && st->window->screen()) {
        out.insert(QStringLiteral("screen_refresh_hz"), st->window->screen()->refreshRate());
        out.insert(QStringLiteral("dpr"), st->window->effectiveDevicePixelRatio());
    }
    out.insert(QStringLiteral("input_events"), st->inputEvents);
    out.insert(QStringLiteral("engine_frames"), st->engineFrames);
    out.insert(QStringLiteral("injected_media_probe_ms"), st->injectedMediaProbeMs);
    QJsonArray swapsJson;
    {
        std::lock_guard<std::mutex> lock(st->swapsMutex);
        for (double ts : st->qtSwaps)
            swapsJson.append(ts);
    }
    out.insert(QStringLiteral("qt_swaps"), swapsJson);
    out.insert(QStringLiteral("page_report"), pageReport);

    QByteArray const jsonBytes = QJsonDocument(out).toJson(QJsonDocument::Compact);
    if (!st->outPath.isEmpty()) {
        QFile f(st->outPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(jsonBytes);
            f.close();
        } else {
            std::cerr << "ravel-scroll-bench: failed to write " << st->outPath.toStdString() << '\n';
        }
    } else {
        std::cout << jsonBytes.constData() << '\n' << std::flush;
    }
    QCoreApplication::exit(error.isEmpty() ? 0 : 1);
}

void finish_bench(std::shared_ptr<BenchState> const& st)
{
    if (st->finished)
        return;
    st->mediaProbeTimer.stop();
    if (!st->view) {
        write_result_and_exit(st, {}, QStringLiteral("view destroyed"));
        return;
    }
    QTimer::singleShot(4000, QCoreApplication::instance(), [st]() {
        if (!st->finished)
            write_result_and_exit(st, {}, QStringLiteral("page report JS evaluation timed out"));
    });
    st->view->evaluateJavaScript(
        QStringLiteral("typeof window.__scrollBenchReport === 'function' ? JSON.stringify(window.__scrollBenchReport()) : JSON.stringify({scrollY: window.scrollY})"),
        [st](QString const& result) {
            QJsonObject parsed;
            auto const doc = QJsonDocument::fromJson(result.toUtf8());
            if (doc.isObject()) {
                parsed = doc.object();
            } else {
                auto const inner = QJsonDocument::fromJson(doc.toVariant().toString().toUtf8());
                if (inner.isObject())
                    parsed = inner.object();
                else
                    parsed.insert(QStringLiteral("raw"), result);
            }
            write_result_and_exit(st, parsed, {});
        });
}

void run_injected_media_probe(std::shared_ptr<BenchState> const& st)
{
    if (st->finished || !st->view)
        return;
    QString const js = QStringLiteral(R"JS(
(() => {
    %1
    const t0 = performance.now();
    const elems = __ravelCollectMedia('video, audio', 64);
    for (const el of elems) {
        __ravelVisibleRect(el);
    }
    return JSON.stringify({ ms: +(performance.now() - t0).toFixed(3), count: elems.length });
})()
)JS")
                           .arg(Ravel::media_filter_helpers_js());
    st->view->evaluateJavaScript(js, [st](QString const& result) {
        if (st->finished)
            return;
        auto doc = QJsonDocument::fromJson(result.toUtf8());
        if (!doc.isObject())
            doc = QJsonDocument::fromJson(doc.toVariant().toString().toUtf8());
        if (doc.isObject())
            st->injectedMediaProbeMs.append(doc.object().value(QStringLiteral("ms")).toDouble(-1.0));
    });
}

void dispatch_step(std::shared_ptr<BenchState> const& st)
{
    if (st->finished || !st->view || !st->window)
        return;

    QPointF const localPos(st->view->width() * 0.5, st->view->height() * 0.5);
    QPointF const globalPos = st->view->mapToGlobal(localPos);
    double const t = monotonic_ms();

    if (st->stepIndex == 0)
        st->inputStartMs = t;

    if (st->mode == QStringLiteral("wheel_single") || st->mode == QStringLiteral("wheel_burst")) {
        int const totalSteps = (st->mode == QStringLiteral("wheel_single")) ? 1 : st->notches;
        if (st->stepIndex < totalSteps) {
            QWheelEvent ev(
                localPos,
                globalPos,
                QPoint(0, 0),
                QPoint(0, st->wheelAngleDeltaY),
                Qt::NoButton,
                Qt::NoModifier,
                Qt::NoScrollPhase,
                false,
                Qt::MouseEventNotSynthesized);
            QCoreApplication::sendEvent(st->view.data(), &ev);
            QJsonObject rec;
            rec.insert(QStringLiteral("t_ms"), t);
            rec.insert(QStringLiteral("idx"), st->stepIndex);
            rec.insert(QStringLiteral("kind"), QStringLiteral("wheel_discrete"));
            rec.insert(QStringLiteral("angle_y"), st->wheelAngleDeltaY);
            st->inputEvents.append(rec);
            st->inputEndMs = t;
            st->stepIndex++;
            if (st->stepIndex < totalSteps)
                return;
        }
        st->stepTimer.stop();
        QTimer::singleShot(st->tailMs, QCoreApplication::instance(), [st]() { finish_bench(st); });
        return;
    }

    if (st->mode == QStringLiteral("touchpad_swipe")) {
        int const totalSteps = st->touchpadSteps + 1;
        if (st->stepIndex < totalSteps) {
            bool const isEnd = (st->stepIndex == st->touchpadSteps);
            Qt::ScrollPhase const phase = (st->stepIndex == 0)
                ? Qt::ScrollBegin
                : (isEnd ? Qt::ScrollEnd : Qt::ScrollUpdate);
            QPoint const pix = isEnd ? QPoint(0, 0) : QPoint(0, st->touchpadPixelDeltaY);
            QPoint const ang = isEnd ? QPoint(0, 0) : QPoint(0, st->touchpadAngleDeltaY);
            QWheelEvent ev(
                localPos,
                globalPos,
                pix,
                ang,
                Qt::NoButton,
                Qt::NoModifier,
                phase,
                false,
                Qt::MouseEventSynthesizedBySystem);
            QCoreApplication::sendEvent(st->view.data(), &ev);
            QJsonObject rec;
            rec.insert(QStringLiteral("t_ms"), t);
            rec.insert(QStringLiteral("idx"), st->stepIndex);
            rec.insert(QStringLiteral("kind"), isEnd ? QStringLiteral("touchpad_end") : QStringLiteral("touchpad_update"));
            rec.insert(QStringLiteral("pixel_y"), pix.y());
            rec.insert(QStringLiteral("angle_y"), ang.y());
            st->inputEvents.append(rec);
            st->inputEndMs = t;
            st->stepIndex++;
            if (st->stepIndex < totalSteps)
                return;
        }
        st->stepTimer.stop();
        QTimer::singleShot(st->tailMs, QCoreApplication::instance(), [st]() { finish_bench(st); });
        return;
    }

    if (st->mode == QStringLiteral("keyboard_pgdn")) {
        if (st->stepIndex < st->notches) {
            QKeyEvent press(QEvent::KeyPress, Qt::Key_PageDown, Qt::NoModifier);
            QKeyEvent release(QEvent::KeyRelease, Qt::Key_PageDown, Qt::NoModifier);
            QCoreApplication::sendEvent(st->view.data(), &press);
            QCoreApplication::sendEvent(st->view.data(), &release);
            QJsonObject rec;
            rec.insert(QStringLiteral("t_ms"), t);
            rec.insert(QStringLiteral("idx"), st->stepIndex);
            rec.insert(QStringLiteral("kind"), QStringLiteral("key_pgdn"));
            st->inputEvents.append(rec);
            st->inputEndMs = t;
            st->stepIndex++;
            if (st->stepIndex < st->notches)
                return;
        }
        st->stepTimer.stop();
        QTimer::singleShot(st->tailMs, QCoreApplication::instance(), [st]() { finish_bench(st); });
        return;
    }

    st->stepTimer.stop();
    write_result_and_exit(st, {}, QStringLiteral("unknown bench mode: ") + st->mode);
}

void begin_input_sequence(std::shared_ptr<BenchState> const& st)
{
    if (st->started || st->finished || !st->view || !st->window)
        return;
    st->started = true;
    st->view->forceActiveFocus();
    st->benchStartMs = monotonic_ms();

    QObject::connect(st->view.data(), &Ravel::RavelWebViewItem::framePainted, QCoreApplication::instance(), [st](int w, int h) {
        if (st->finished)
            return;
        QJsonObject rec;
        rec.insert(QStringLiteral("t_ms"), monotonic_ms());
        rec.insert(QStringLiteral("w"), w);
        rec.insert(QStringLiteral("h"), h);
        st->engineFrames.append(rec);
    });
    QObject::connect(st->window.data(), &QQuickWindow::frameSwapped, QCoreApplication::instance(), [st]() {
        double const ts = monotonic_ms();
        std::lock_guard<std::mutex> lock(st->swapsMutex);
        if (!st->finished)
            st->qtSwaps.push_back(ts);
    }, Qt::DirectConnection);

    st->view->runJavaScript(QStringLiteral("if (typeof window.__scrollBenchStart === 'function') window.__scrollBenchStart();"));

    if (st->mediaProbeIntervalMs > 0) {
        run_injected_media_probe(st);
        st->mediaProbeTimer.setInterval(st->mediaProbeIntervalMs);
        QObject::connect(&st->mediaProbeTimer, &QTimer::timeout, QCoreApplication::instance(), [st]() {
            run_injected_media_probe(st);
        });
        st->mediaProbeTimer.start();
    }

    QTimer::singleShot(100, QCoreApplication::instance(), [st]() {
        if (st->finished)
            return;
        int interval = st->notchIntervalMs;
        if (st->mode == QStringLiteral("touchpad_swipe"))
            interval = st->touchpadIntervalMs;
        st->stepTimer.setTimerType(Qt::PreciseTimer);
        st->stepTimer.setInterval(std::max(1, interval));
        QObject::connect(&st->stepTimer, &QTimer::timeout, QCoreApplication::instance(), [st]() {
            dispatch_step(st);
        });
        dispatch_step(st);
        if (!st->finished && (st->mode != QStringLiteral("wheel_single")))
            st->stepTimer.start();
    });
}

bool pump_until(std::function<bool()> const& pred, int timeoutMs)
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

void pump_ms(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

class ScrollSnapFixtureServer {
public:
    ~ScrollSnapFixtureServer() { stop(); }

    bool start()
    {
        m_listenFd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (m_listenFd < 0)
            return false;
        int yes = 1;
        (void)::setsockopt(m_listenFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(m_listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            stop();
            return false;
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(m_listenFd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            stop();
            return false;
        }
        m_port = ntohs(addr.sin_port);
        if (::listen(m_listenFd, 8) != 0) {
            stop();
            return false;
        }
        m_stopping.store(false);
        m_thread = std::thread([this]() { serveLoop(); });
        return true;
    }

    void stop()
    {
        m_stopping.store(true);
        if (m_thread.joinable())
            m_thread.join();
        if (m_listenFd >= 0) {
            ::close(m_listenFd);
            m_listenFd = -1;
        }
    }

    QString baseUrl() const
    {
        return QStringLiteral("http://127.0.0.1:%1").arg(m_port);
    }

private:
    static QByteArray htmlResponse(QByteArray const& body)
    {
        return QByteArrayLiteral("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
                                 "Cache-Control: no-store\r\nConnection: close\r\nContent-Length: ")
            + QByteArray::number(body.size()) + QByteArrayLiteral("\r\n\r\n") + body;
    }

    static QByteArray pageForPath(QByteArray const& path)
    {
        if (path == "/snap-outer") {
            return htmlResponse(QByteArrayLiteral(
                "<!doctype html><html><head><style>"
                "html{scroll-snap-type:y mandatory;margin:0}body{margin:0}"
                "section{height:100vh;scroll-snap-align:start;font:40px sans-serif;"
                "display:flex;align-items:center;justify-content:center}"
                "section:nth-child(odd){background:#cde}section:nth-child(even){background:#edc}"
                "</style></head><body>"
                "<section>1</section><section>2</section><section>3</section><section>4</section><section>5</section>"
                "<section>6</section><section>7</section><section>8</section><section>9</section><section>10</section>"
                "<script>window.__scrollBenchReport=function(){return {final:Math.round(window.scrollY),vh:window.innerHeight};};</script>"
                "</body></html>"));
        }
        if (path == "/snap-inner") {
            return htmlResponse(QByteArrayLiteral(
                "<!doctype html><html><head><style>"
                "body{margin:0}#f{height:100vh;overflow-y:scroll;scroll-snap-type:y mandatory}"
                "#f div{height:100vh;scroll-snap-align:start;font:40px sans-serif}"
                "#f div:nth-child(odd){background:#cde}#f div:nth-child(even){background:#edc}"
                "</style></head><body>"
                "<div id=f><div>1</div><div>2</div><div>3</div><div>4</div><div>5</div></div>"
                "<script>var f=document.getElementById('f');"
                "window.__scrollBenchReport=function(){return {final:Math.round(f.scrollTop),vh:window.innerHeight};};</script>"
                "</body></html>"));
        }
        if (path == "/plain") {
            return htmlResponse(QByteArrayLiteral(
                "<!doctype html><html><body style=\"margin:0\">"
                "<div style=\"height:20000px;background:linear-gradient(#fff,#000)\"></div>"
                "<script>window.__scrollBenchReport=function(){return {final:Math.round(window.scrollY),vh:window.innerHeight};};</script>"
                "</body></html>"));
        }
        return QByteArrayLiteral("HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    }

    void serveLoop()
    {
        while (!m_stopping.load()) {
            pollfd pfd {};
            pfd.fd = m_listenFd;
            pfd.events = POLLIN;
            int const pr = ::poll(&pfd, 1, 100);
            if (pr <= 0 || !(pfd.revents & POLLIN))
                continue;
            int const cfd = ::accept(m_listenFd, nullptr, nullptr);
            if (cfd < 0)
                continue;
            char buf[4096];
            ssize_t const n = ::recv(cfd, buf, sizeof(buf) - 1, 0);
            if (n > 0) {
                buf[n] = '\0';
                QByteArray const req(buf, static_cast<qsizetype>(n));
                qsizetype const lineEnd = req.indexOf("\r\n");
                QByteArray const firstLine = lineEnd >= 0 ? req.left(lineEnd) : req;
                QList<QByteArray> const parts = firstLine.split(' ');
                QByteArray target = parts.size() >= 2 ? parts.at(1) : QByteArrayLiteral("/");
                qsizetype const q = target.indexOf('?');
                if (q >= 0)
                    target = target.left(q);
                QByteArray const resp = pageForPath(target);
                (void)::send(cfd, resp.constData(), static_cast<size_t>(resp.size()), MSG_NOSIGNAL);
            }
            ::close(cfd);
        }
    }

    int m_listenFd { -1 };
    int m_port { 0 };
    std::atomic<bool> m_stopping { false };
    std::thread m_thread;
};

int run_scroll_snap_verify(Ravel::RavelWebViewItem* view, QQuickWindow* window)
{
    struct SnapCase {
        char const* name;
        char const* motionMode;
        bool smooth;
        char const* path;
        int notches;
        int minFinal;
        char const* knownFailRef;
    };
    SnapCase const cases[] = {
        { "outer-snap.smooth-on", "full", true, "/snap-outer", 1, 700, "" },
        { "outer-snap.reduced-motion", "reduced", true, "/snap-outer", 1, 700, "" },
        { "inner-snap.smooth-on", "full", true, "/snap-inner", 1, 700, "" },
        { "inner-snap.reduced-motion", "reduced", true, "/snap-inner", 1, 700, "" },
        { "plain.smooth-off", "full", false, "/plain", 3, 200, "" },
        { "outer-snap.smooth-off", "full", false, "/snap-outer", 1, 700, "RAV-89" },
        { "inner-snap.smooth-off", "full", false, "/snap-inner", 1, 700, "RAV-89" },
    };

    ScrollSnapFixtureServer server;
    if (!server.start()) {
        std::cerr << "FAIL scroll-snap-fixture-server (failed to bind loopback socket)\n";
        return 1;
    }

    auto* cfg = Ravel::RavelConfig::instance();
    int failures = 0;
    int idx = 0;
    for (auto const& c : cases) {
        ++idx;
        cfg->setMotionMode(QString::fromLatin1(c.motionMode));
        cfg->setScrollingSmooth(c.smooth);
        pump_ms(100);

        QString const marker = QStringLiteral("case=%1").arg(idx);
        QString const url = server.baseUrl() + QString::fromLatin1(c.path) + QLatin1Char('?') + marker;
        view->loadUrl(url);
        bool const loaded = pump_until([&]() {
            return !view->isLoading() && view->hasFrame() && view->url().contains(marker);
        }, 15000);
        if (!loaded) {
            std::cerr << "FAIL " << c.name << " (page load timed out: " << url.toStdString() << ")\n" << std::flush;
            ++failures;
            continue;
        }
        pump_ms(800);
        view->forceActiveFocus();

        QPointF const localPos(view->width() * 0.5, view->height() * 0.5);
        QPointF const globalPos = view->mapToGlobal(localPos);
        for (int n = 0; n < c.notches; ++n) {
            QWheelEvent ev(
                localPos,
                globalPos,
                QPoint(0, 0),
                QPoint(0, -120),
                Qt::NoButton,
                Qt::NoModifier,
                Qt::NoScrollPhase,
                false,
                Qt::MouseEventNotSynthesized);
            QCoreApplication::sendEvent(view, &ev);
            if (n + 1 < c.notches)
                pump_ms(120);
        }
        pump_ms(1600);

        bool gotReport = false;
        int finalVal = -1;
        view->evaluateJavaScript(
            QStringLiteral("typeof window.__scrollBenchReport === 'function' ? JSON.stringify(window.__scrollBenchReport()) : JSON.stringify({final:-1})"),
            [&](QString const& result) {
                auto doc = QJsonDocument::fromJson(result.toUtf8());
                if (!doc.isObject())
                    doc = QJsonDocument::fromJson(doc.toVariant().toString().toUtf8());
                if (doc.isObject()) {
                    finalVal = doc.object().value(QStringLiteral("final")).toInt(-1);
                    gotReport = true;
                }
            });
        pump_until([&]() { return gotReport; }, 4000);

        bool const met = gotReport && finalVal >= c.minFinal;
        if (!gotReport) {
            std::cerr << "FAIL " << c.name << " (report JS timed out)\n" << std::flush;
            ++failures;
        } else if (c.knownFailRef[0] != '\0') {
            if (met) {
                std::cout << "XPASS " << c.name << " (" << c.knownFailRef
                          << "; final=" << finalVal << " >= " << c.minFinal << ")\n" << std::flush;
            } else {
                std::cout << "KNOWN-FAIL " << c.name << " (" << c.knownFailRef
                          << "; final=" << finalVal << " < " << c.minFinal << ")\n" << std::flush;
            }
        } else if (met) {
            std::cout << "PASS " << c.name << " (final=" << finalVal << " >= " << c.minFinal << ")\n" << std::flush;
        } else {
            std::cerr << "FAIL " << c.name << " (final=" << finalVal << " < " << c.minFinal << ")\n" << std::flush;
            ++failures;
        }
    }

    server.stop();
    std::cout << "ravel-scroll-bench: verify-scroll-snap summary: failures=" << failures << '\n' << std::flush;
    Q_UNUSED(window);
    return failures == 0 ? 0 : 1;
}

}

int main(int argc, char* argv[])
{
    ::signal(SIGPIPE, SIG_IGN);
    apply_gl_and_qt_env_fallbacks();

    QApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("RavelScrollBench"));

    QCommandLineParser parser;
    parser.addHelpOption();
    QCommandLineOption const specOption(
        QStringLiteral("spec"),
        QStringLiteral("Path to JSON benchmark spec."),
        QStringLiteral("path"));
    QCommandLineOption const verifyScrollSnapOption(
        QStringLiteral("verify-scroll-snap"),
        QStringLiteral("Run scroll-snap wheel checks (RAV-99; smooth-off snap cases are known-fail for RAV-89)."));
    parser.addOption(specOption);
    parser.addOption(verifyScrollSnapOption);
    parser.process(app);

    bool const verifyScrollSnap = parser.isSet(verifyScrollSnapOption);
    QString const specPath = parser.value(specOption).trimmed();
    QJsonObject obj;
    if (!verifyScrollSnap) {
        if (specPath.isEmpty()) {
            std::cerr << "ravel-scroll-bench: --spec=<path.json> or --verify-scroll-snap is required\n";
            return 2;
        }

        QFile f(specPath);
        if (!f.open(QIODevice::ReadOnly)) {
            std::cerr << "ravel-scroll-bench: cannot open spec: " << specPath.toStdString() << '\n';
            return 2;
        }
        auto const doc = QJsonDocument::fromJson(f.readAll());
        if (!doc.isObject()) {
            std::cerr << "ravel-scroll-bench: invalid JSON spec\n";
            return 2;
        }
        obj = doc.object();
    } else {
        Ravel::RavelConfig::instance()->setPersistenceEnabled(false);
    }

    Ravel::start_presentation_gpu_probe();
    ScopeGuard joinProbe { [] { (void)Ravel::presentation_gpu_info(); } };

    auto libexecOrError = Ravel::RavelWebApplication::resolve_ladybird_libexec_dir();
    if (libexecOrError.is_error()) {
        std::cerr << "ravel-scroll-bench: "
                  << libexecOrError.error().string_literal().characters_without_null_termination() << '\n';
        return 1;
    }

    char arg0[] = "ravel-scroll-bench";
    char tempProfile[] = "--temporary-profile";
    char* syntheticArgv[2] = { arg0, tempProfile };
    Vector<AK::StringView> argViews;
    argViews.append(AK::StringView(syntheticArgv[0], std::strlen(syntheticArgv[0])));
    argViews.append(AK::StringView(syntheticArgv[1], std::strlen(syntheticArgv[1])));
    Main::Arguments engineArgs {
        .argc = 2,
        .argv = syntheticArgv,
        .strings = argViews.span(),
    };

    auto webAppOrError = Ravel::RavelWebApplication::create(
        engineArgs,
        libexecOrError.release_value(),
        Ravel::RavelWebApplication::EventLoopMode::QtGui,
        Ravel::RavelWebApplication::ProcessCoordination::Isolated);
    if (webAppOrError.is_error()) {
        std::cerr << "ravel-scroll-bench: failed to initialize Ladybird WebView application: "
                  << webAppOrError.error().string_literal().characters_without_null_termination() << '\n';
        return 1;
    }
    auto webApp = webAppOrError.release_value();

    int const winW = obj.value(QStringLiteral("width")).toInt(1280);
    int const winH = obj.value(QStringLiteral("height")).toInt(800);

    QQuickWindow window;
    window.setTitle(QStringLiteral("Ravel Scroll Bench"));
    window.setColor(QColor(0x0f, 0x0f, 0x0f));
    window.resize(winW, winH);
    window.show();

    auto* view = new Ravel::RavelWebViewItem();
    view->setParentItem(window.contentItem());
    view->setX(0);
    view->setY(0);
    view->setWidth(winW);
    view->setHeight(winH);
    view->setVisible(true);
    static_cast<QQmlParserStatus*>(view)->componentComplete();

    if (verifyScrollSnap) {
        int const rc = run_scroll_snap_verify(view, &window);
        view->shutdown();
        return rc;
    }

    auto st = std::make_shared<BenchState>();
    st->url = obj.value(QStringLiteral("url")).toString();
    st->mode = obj.value(QStringLiteral("mode")).toString(QStringLiteral("wheel_burst"));
    st->outPath = obj.value(QStringLiteral("out")).toString();
    st->waitAfterLoadMs = obj.value(QStringLiteral("wait_after_load_ms")).toInt(900);
    st->loadTimeoutMs = obj.value(QStringLiteral("load_timeout_ms")).toInt(28000);
    st->notches = obj.value(QStringLiteral("notches")).toInt(12);
    st->notchIntervalMs = obj.value(QStringLiteral("notch_interval_ms")).toInt(65);
    st->tailMs = obj.value(QStringLiteral("tail_ms")).toInt(600);
    st->wheelAngleDeltaY = obj.value(QStringLiteral("wheel_angle_delta_y")).toInt(-120);
    st->touchpadSteps = obj.value(QStringLiteral("touchpad_steps")).toInt(30);
    st->touchpadIntervalMs = obj.value(QStringLiteral("touchpad_interval_ms")).toInt(8);
    st->touchpadPixelDeltaY = obj.value(QStringLiteral("touchpad_pixel_delta_y")).toInt(-10);
    st->touchpadAngleDeltaY = obj.value(QStringLiteral("touchpad_angle_delta_y")).toInt(-30);
    st->mediaProbeIntervalMs = obj.value(QStringLiteral("media_probe_interval_ms")).toInt(0);
    st->window = &window;
    st->view = view;

    st->loadWatchdog.setSingleShot(true);
    st->loadWatchdog.setInterval(st->loadTimeoutMs);
    QObject::connect(&st->loadWatchdog, &QTimer::timeout, &app, [st]() {
        write_result_and_exit(st, {}, QStringLiteral("scroll bench timed out"));
    });
    st->loadWatchdog.start();

    st->settleTimer.setSingleShot(true);
    QObject::connect(&st->settleTimer, &QTimer::timeout, &app, [st]() {
        begin_input_sequence(st);
    });

    auto checkLoaded = [st]() {
        if (st->started || st->finished || !st->view)
            return;
        QString const targetPath = st->url.section(QLatin1Char('/'), 3);
        bool const urlMatches = targetPath.isEmpty() || st->view->url().contains(targetPath)
            || (st->url.contains(QStringLiteral("youtube.com")) && st->view->url().contains(QStringLiteral("youtube.com")));
        if (!st->view->isLoading() && st->view->hasFrame() && urlMatches) {
            if (!st->settleTimer.isActive())
                st->settleTimer.start(st->waitAfterLoadMs);
        }
    };
    QObject::connect(view, &Ravel::RavelWebViewItem::isLoadingChanged, &app, checkLoaded);
    QObject::connect(view, &Ravel::RavelWebViewItem::hasFrameChanged, &app, checkLoaded);
    QObject::connect(view, &Ravel::RavelWebViewItem::framePainted, &app, [checkLoaded](int, int) {
        checkLoaded();
    });
    QTimer::singleShot(0, &app, [view, st]() {
        view->loadUrl(st->url);
    });

    int const rc = app.exec();
    view->shutdown();
    return rc;
}
