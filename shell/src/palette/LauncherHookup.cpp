#include "palette/LauncherHookup.h"

#include "config/HostEnvironment.h"
#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace Ravel {

namespace {

constexpr int TimeoutMs = 5000;

QString& launchWrapper()
{
    static QString path;
    return path;
}

QString ravelCommand()
{
    QStringList places;
#if RAVEL_BUILD_TESTS
    places << qEnvironmentVariable("RAVEL_BIN");
#endif
    // main has already checked the wrapper against the immutable Nix store.
    // A missing companion must never select an unrelated program on PATH.
    for (QString const& shell : { launchWrapper(), QCoreApplication::applicationFilePath() }) {
        if (!shell.isEmpty())
            places << QFileInfo(shell).absolutePath() + QStringLiteral("/ravel");
    }
    for (QString const& place : places) {
        QFileInfo const file(place);
        if (!place.isEmpty() && file.isFile() && file.isExecutable())
            return file.absoluteFilePath();
    }
    return {};
}

}

LauncherHookup::LauncherHookup(QObject* parent)
    : QObject(parent)
{
    m_process.setStandardInputFile(QProcess::nullDevice());
    m_process.setChildProcessModifier(HostEnvironment::restoreHostLimitsInChild);
    connect(&m_process, &QProcess::finished, this, &LauncherHookup::commandEnded);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            commandEnded();
    });
    m_limit.setSingleShot(true);
    m_limit.setInterval(TimeoutMs);
    connect(&m_limit, &QTimer::timeout, &m_process, &QProcess::kill); // which ends it, as a failure
}

LauncherHookup* LauncherHookup::instance()
{
    static auto* only = new LauncherHookup;
    return only;
}

LauncherHookup* LauncherHookup::create(QQmlEngine*, QJSEngine*)
{
    QJSEngine::setObjectOwnership(instance(), QJSEngine::CppOwnership);
    return instance();
}

void LauncherHookup::setLaunchWrapper(QString const& path) { launchWrapper() = path; }

void LauncherHookup::connectTo(QString const& launcher) { add(QStringLiteral("connect"), launcher); }
void LauncherHookup::disconnectFrom(QString const& launcher) { add(QStringLiteral("disconnect"), launcher); }

void LauncherHookup::add(QString const& verb, QString const& launcher)
{
    bool const wasBusy = isBusy();
    m_queue.append({ verb, launcher });
    if (wasBusy)
        return;
    emit busyChanged();
    QMetaObject::invokeMethod(this, &LauncherHookup::next, Qt::QueuedConnection);
}

void LauncherHookup::next()
{
    if (m_running || m_queue.isEmpty())
        return;
    QString const verb = m_queue.first()[0], launcher = m_queue.first()[1];
    static QRegularExpression const validName(QStringLiteral("\\A[a-z0-9-]+\\z"));
    if (!validName.match(launcher).hasMatch()) {
        finish(false, false);
        return;
    }
    // Runic's palette reads Ravel by itself, and a profile that keeps nothing leaves nothing behind.
    if (launcher == QStringLiteral("runic") || !RavelConfig::instance()->persistenceEnabled()) {
        finish(true, false);
        return;
    }
    QString const command = ravelCommand();
    if (command.isEmpty()) {
        finish(false, false);
        return;
    }
    m_running = true;
    m_process.setProcessEnvironment(HostEnvironment::forHostPrograms());
    m_limit.start();
    m_process.start(command, { QStringLiteral("--json"), QStringLiteral("launchers"), verb, QStringLiteral("--"), launcher });
}

// Told from what the command says, not from its exit code: the engine collects every child process
// that ends, so Qt may not get to see the code.
void LauncherHookup::commandEnded()
{
    if (!m_running)
        return;
    m_running = false;
    m_limit.stop();
    QJsonValue const changed = QJsonDocument::fromJson(m_process.readAllStandardOutput()).object().value(QStringLiteral("changed"));
    finish(changed.isBool(), changed.toBool());
}

void LauncherHookup::finish(bool ok, bool changed)
{
    QStringList const done = m_queue.takeFirst();
    if (done[0] == QStringLiteral("connect"))
        emit connected(done[1], ok, changed);
    if (m_queue.isEmpty())
        emit busyChanged();
    else
        QMetaObject::invokeMethod(this, &LauncherHookup::next, Qt::QueuedConnection);
}

}
