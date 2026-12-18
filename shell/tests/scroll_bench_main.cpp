// RAV-69: Test-only in-process scroll timing benchmark binary (NOT linked into shipping ravel-shell).
// Runs inside a throwaway HOME/XDG sandbox and private headless Wayland compositor, driving
// in-process QWheelEvent / QKeyEvent directly on RavelWebViewItem without touching host desktop input.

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
#include <QTimer>
#include <QWheelEvent>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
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
    parser.addOption(specOption);
    parser.process(app);

    QString const specPath = parser.value(specOption).trimmed();
    if (specPath.isEmpty()) {
        std::cerr << "ravel-scroll-bench: --spec=<path.json> is required\n";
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
    auto const obj = doc.object();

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
