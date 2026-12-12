#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlError>
#include <QTimer>

#include <iostream>

int main(int argc, char* argv[])
{
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("Ravel"));
    QGuiApplication::setApplicationDisplayName(QStringLiteral("Ravel"));
    QGuiApplication::setOrganizationName(QStringLiteral("Ravel"));
    QGuiApplication::setOrganizationDomain(QStringLiteral("ravelbrowser.com"));
    QGuiApplication::setApplicationVersion(QStringLiteral("0.1.0"));
    QGuiApplication::setDesktopFileName(QStringLiteral("com.ravelbrowser.ravel"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Ravel — Composed for Linux"));
    parser.addHelpOption();
    parser.addVersionOption();

    const QCommandLineOption smokeTestOption(
        QStringLiteral("smoke-test"),
        QStringLiteral("Instantiate QML root window, fail on any QML warning/error, and exit cleanly."));
    parser.addOption(smokeTestOption);
    parser.process(app);

    const bool smokeTest = parser.isSet(smokeTestOption);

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

    const int exitCode = app.exec();
    if (smokeTest && !qmlWarnings.isEmpty()) {
        std::cerr << "ravel-shell: smoke test encountered QML warning(s) during event loop\n";
        return 1;
    }
    return exitCode;
}
