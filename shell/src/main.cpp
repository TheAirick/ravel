#include "engine/HeadlessRunner.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"

#include <LibCore/EventLoop.h>
#include <LibMain/Main.h>

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QQuickWindow>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstring>
#include <iostream>
#include <string_view>

namespace {

bool find_headless_check_arg(int argc, char* argv[], QString& outUrl)
{
    for (int i = 1; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--headless-check" && i + 1 < argc) {
            outUrl = QString::fromLocal8Bit(argv[i + 1]);
            return true;
        }
        constexpr std::string_view prefix = "--headless-check=";
        if (arg.starts_with(prefix)) {
            auto value = arg.substr(prefix.size());
            outUrl = QString::fromLocal8Bit(value.data(), static_cast<qsizetype>(value.size()));
            return true;
        }
    }
    return false;
}

}

int main(int argc, char* argv[])
{
    // Offscreen headless worker mode never creates a QGuiApplication or QQuickWindow,
    // ensuring it cannot steal focus or require a display server.
    QString headlessUrl;
    if (find_headless_check_arg(argc, argv, headlessUrl))
        return Ravel::run_headless_check(argc > 0 ? argv[0] : "ravel-shell", headlessUrl);

    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("Ravel"));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("Ravel"));
    QGuiApplication::setOrganizationName(QStringLiteral("Ravel"));
    QGuiApplication::setOrganizationDomain(QStringLiteral("ravelbrowser.com"));
    QGuiApplication::setApplicationVersion(QStringLiteral(RAVEL_SHELL_VERSION));
    QGuiApplication::setDesktopFileName(QStringLiteral("com.ravelbrowser.ravel"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Ravel — Composed for Linux"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption smokeTestOption(
        QStringLiteral("smoke-test"),
        QStringLiteral("Instantiate QML root window, fail on any QML warning/error, and exit cleanly."));
    const QCommandLineOption renderCheckOption(
        QStringLiteral("render-check"),
        QStringLiteral("Load <url> in RavelWebViewItem, verify a real WebContent frame renders through the Qt Quick scene graph, and exit cleanly."),
        QStringLiteral("url"));
    const QCommandLineOption headlessCheckOption(
        QStringLiteral("headless-check"),
        QStringLiteral("Load <url> in an offscreen HeadlessWebView without creating a window and print JSON."),
        QStringLiteral("url"));

    parser.addOption(smokeTestOption);
    parser.addOption(renderCheckOption);
    parser.addOption(headlessCheckOption);
    parser.addPositionalArgument(QStringLiteral("url"), QStringLiteral("Optional initial URL to open."));
    parser.process(app);

    const bool smokeTest = parser.isSet(smokeTestOption);
    const bool renderCheck = parser.isSet(renderCheckOption);
    const QString renderCheckUrl = parser.value(renderCheckOption);
    const QStringList positionalArgs = parser.positionalArguments();
    const QString initialUrl = renderCheck
        ? renderCheckUrl
        : (positionalArgs.isEmpty() ? QString() : positionalArgs.first());

    OwnPtr<Ravel::RavelWebApplication> webApp;
    int sigtermHandlerId = 0;
    int sigintHandlerId = 0;
    if (!smokeTest) {
        auto libexec_or_error = Ravel::RavelWebApplication::resolve_ladybird_libexec_dir();
        if (libexec_or_error.is_error()) {
            std::cerr << "ravel-shell: "
                      << libexec_or_error.error().string_literal().characters_without_null_termination()
                      << '\n';
            return 1;
        }

        char arg0_fallback[] = "ravel-shell";
        char temp_profile[] = "--temporary-profile";
        char* synthetic_argv[2] = {
            argc > 0 ? argv[0] : arg0_fallback,
            temp_profile,
        };
        int const synthetic_argc = 2;
        Vector<AK::StringView> arg_views;
        for (int i = 0; i < synthetic_argc; ++i)
            arg_views.append(AK::StringView(synthetic_argv[i], std::strlen(synthetic_argv[i])));

        Main::Arguments engine_args {
            .argc = synthetic_argc,
            .argv = synthetic_argv,
            .strings = arg_views.span(),
        };

        auto web_app_or_error = Ravel::RavelWebApplication::create(
            engine_args,
            libexec_or_error.release_value(),
            Ravel::RavelWebApplication::EventLoopMode::QtGui,
            Ravel::RavelWebApplication::ProcessCoordination::Isolated);
        if (web_app_or_error.is_error()) {
            std::cerr << "ravel-shell: failed to initialize Ladybird WebView application: "
                      << web_app_or_error.error().string_literal().characters_without_null_termination()
                      << '\n';
            return 1;
        }
        webApp = web_app_or_error.release_value();
        // Present CPU-shared backing stores cleanly into Qt Quick QSGTexture on both Wayland and offscreen.
        webApp->notify_compositor_gpu_presentation_unavailable();

        // Ensure SIGTERM / SIGINT unwind cleanly through Qt and Ladybird ProcessManager
        // so zero WebContent/RequestServer/Compositor helper processes are orphaned.
        sigtermHandlerId = Core::EventLoop::register_signal(SIGTERM, [](int) {
            QTimer::singleShot(0, QCoreApplication::instance(), []() {
                QCoreApplication::exit(0);
            });
        });
        sigintHandlerId = Core::EventLoop::register_signal(SIGINT, [](int) {
            QTimer::singleShot(0, QCoreApplication::instance(), []() {
                QCoreApplication::exit(0);
            });
        });
    }

    int exitCode = 0;
    {
        QQmlApplicationEngine engine;
        QList<QQmlError> qmlWarnings;

        QObject::connect(
            &engine,
            &QQmlApplicationEngine::warnings,
            &app,
            [&qmlWarnings](const QList<QQmlError>& warnings) {
                for (const auto& warning : warnings) {
                    qmlWarnings.append(warning);
                    std::cerr << "QML warning: " << warning.toString().toStdString() << '\n';
                }
            });

        QObject::connect(
            &engine,
            &QQmlApplicationEngine::objectCreationFailed,
            &app,
            []() { QCoreApplication::exit(1); },
            Qt::QueuedConnection);

        if (!initialUrl.isEmpty())
            engine.setInitialProperties({ { QStringLiteral("initialUrl"), initialUrl } });

        engine.loadFromModule(QStringLiteral("Ravel.Shell"), QStringLiteral("Main"));

        if (engine.rootObjects().isEmpty()) {
            std::cerr << "ravel-shell: failed to instantiate Main.qml\n";
            return 1;
        }

        if (smokeTest) {
            if (!qmlWarnings.isEmpty()) {
                std::cerr << "ravel-shell: smoke test failed with "
                          << qmlWarnings.size() << " QML warning(s)\n";
                return 1;
            }
            QTimer::singleShot(0, &app, &QCoreApplication::quit);
        }

        QTimer renderTimeout;
        if (renderCheck) {
            auto* rootObj = engine.rootObjects().first();
            auto* rootWindow = qobject_cast<QQuickWindow*>(rootObj);
            auto* webView = rootObj->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("webView"));
            if (!rootWindow || !webView) {
                std::cerr << "ravel-shell: render-check could not locate QQuickWindow or RavelWebViewItem\n";
                return 1;
            }

            bool completed = false;
            std::atomic<bool> readyForSceneGraph { false };
            bool pageLoaded = false;
            bool sceneGraphRendered = false;
            int lastWidth = 0;
            int lastHeight = 0;

            auto tryFinish = [&]() {
                if (completed || !webView->hasFrame() || !pageLoaded)
                    return;

                if (!readyForSceneGraph.exchange(true)) {
                    // Request an explicit Qt Quick scene-graph render pass now that a real
                    // WebContent frame is available so updatePaintNode + QSG rendering are exercised.
                    webView->update();
                    rootWindow->update();
                }

                if (!sceneGraphRendered)
                    return;

                completed = true;
                renderTimeout.stop();

                auto const& frame = webView->lastFrameImage();
                QRgb const corner = frame.isNull() ? 0 : frame.pixel(0, 0);
                bool hasVariance = false;
                if (!frame.isNull()) {
                    int const stepX = std::max(1, frame.width() / 64);
                    int const stepY = std::max(1, frame.height() / 64);
                    for (int y = 0; y < frame.height() && !hasVariance; y += stepY) {
                        for (int x = 0; x < frame.width(); x += stepX) {
                            if (frame.pixel(x, y) != corner) {
                                hasVariance = true;
                                break;
                            }
                        }
                    }
                }

                bool const expectVariance = renderCheckUrl != QStringLiteral("about:blank");
                if (frame.isNull() || (expectVariance && !hasVariance)) {
                    std::cerr << "ravel-shell: render-check failed (frame empty or uniform, corner=#"
                              << std::hex << (corner & 0xFFFFFFu) << std::dec << ")\n";
                    QTimer::singleShot(0, &app, []() { QCoreApplication::exit(1); });
                    return;
                }

                std::cout << "ravel-shell: render-check OK (hasFrame=true, sceneGraphRendered=true, frame="
                          << lastWidth << "x" << lastHeight
                          << ", corner=#" << std::hex << (corner & 0xFFFFFFu) << std::dec
                          << ", nonUniform=" << (hasVariance ? "true" : "false")
                          << ", title=\"" << webView->title().toStdString() << "\")\n"
                          << std::flush;
                QTimer::singleShot(0, &app, []() { QCoreApplication::exit(0); });
            };

            QObject::connect(webView, &Ravel::RavelWebViewItem::framePainted, &app, [&](int w, int h) {
                lastWidth = w;
                lastHeight = h;
                tryFinish();
            });

            QObject::connect(webView, &Ravel::RavelWebViewItem::loadFinished, &app, [&](QString const& loaded) {
                if (loaded != QStringLiteral("about:blank") || renderCheckUrl == QStringLiteral("about:blank")) {
                    pageLoaded = true;
                    tryFinish();
                }
            });

            // afterRendering fires on the Qt Quick render thread after updatePaintNode() and
            // scene-graph rendering complete; bounce back to the main thread via QueuedConnection.
            QObject::connect(
                rootWindow,
                &QQuickWindow::afterRendering,
                &app,
                [&]() {
                    if (!readyForSceneGraph.load())
                        return;
                    sceneGraphRendered = true;
                    tryFinish();
                },
                Qt::QueuedConnection);

            renderTimeout.setSingleShot(true);
            QObject::connect(&renderTimeout, &QTimer::timeout, &app, [&]() {
                if (completed)
                    return;
                completed = true;
                std::cerr << "ravel-shell: render-check timed out (hasFrame="
                          << (webView->hasFrame() ? "true" : "false")
                          << ", pageLoaded=" << (pageLoaded ? "true" : "false")
                          << ", sceneGraphRendered=" << (sceneGraphRendered ? "true" : "false") << ")\n";
                QCoreApplication::exit(1);
            });
            renderTimeout.start(15000);
        }

        exitCode = app.exec();

        if ((smokeTest || renderCheck) && !qmlWarnings.isEmpty()) {
            std::cerr << "ravel-shell: encountered " << qmlWarnings.size()
                      << " QML warning(s) during event loop\n";
            exitCode = 1;
        }

        for (auto* rootObj : engine.rootObjects()) {
            if (auto* webView = rootObj->findChild<Ravel::RavelWebViewItem*>(QStringLiteral("webView")))
                webView->shutdown();
        }
    }

    if (sigtermHandlerId != 0)
        Core::EventLoop::unregister_signal(sigtermHandlerId);
    if (sigintHandlerId != 0)
        Core::EventLoop::unregister_signal(sigintHandlerId);

    // Destroy RavelWebApplication after QML engine teardown so all WebContent/RequestServer/Compositor
    // helper processes are terminated and reaped cleanly.
    webApp.clear();
    return exitCode;
}
