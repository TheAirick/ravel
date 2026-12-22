#pragma once

#include <QObject>
#include <QProcess>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QTimer>

namespace Ravel {

// RAV-182: connects a desktop launcher to Ravel, by running `ravel launchers connect <name>`. That
// command owns the recipes: it backs up what it replaces, and refuses files another tool looks after.
// Runs in the background, one at a time.
class LauncherHookup : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool busy READ isBusy NOTIFY busyChanged)

public:
    explicit LauncherHookup(QObject* parent = nullptr);
    static LauncherHookup* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);
    static LauncherHookup* instance();

    // The start script a package put in front of ravel-shell; the ravel command sits beside it.
    static void setLaunchWrapper(QString const& path);

    bool isBusy() const { return !m_queue.isEmpty(); }
    Q_INVOKABLE void connectTo(QString const& launcher);
    Q_INVOKABLE void disconnectFrom(QString const& launcher);

signals:
    void busyChanged();
    // `changed`: this put something there that was not there before.
    void connected(QString const& launcher, bool ok, bool changed);

private:
    void add(QString const& verb, QString const& launcher);
    void next();
    void commandEnded();
    void finish(bool ok, bool changed);

    QProcess m_process;
    QTimer m_limit;
    bool m_running { false };
    QList<QStringList> m_queue; // verb, launcher
};

}
