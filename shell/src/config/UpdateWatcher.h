#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QTimer>

#include <functional>
#include <sys/types.h>

namespace Ravel {

// Watches the running Ravel binary for on-disk updates (e.g. rebuilds or package upgrades)
// and surfaces a quiet Ardia-style "Update ready — Restart" pill in SidebarTray.
// Strictly disabled by default in tests, verify modes, smoke-test, and RAVEL_NO_SESSION runs.
class UpdateWatcher : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY updateAvailableChanged)
    Q_PROPERTY(QString updateSummary READ updateSummary NOTIFY updateAvailableChanged)
    Q_PROPERTY(bool restartRequestedForTesting READ restartRequestedForTesting NOTIFY restartRequestedForTestingChanged)

public:
    struct BinaryStamp {
        bool valid { false };
        dev_t dev { 0 };
        ino_t ino { 0 };
        off_t size { 0 };
        qint64 mtimeNs { 0 };

        bool operator==(BinaryStamp const& other) const = default;
    };

    // Non-default constructor ensures Qt6 QML_SINGLETON always routes via create() -> instance().
    explicit UpdateWatcher(bool standaloneForTesting, QObject* parent = nullptr);
    ~UpdateWatcher() override = default;

    static UpdateWatcher* instance();
    static UpdateWatcher* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static BinaryStamp probeBinary(QString const& filePath);

    bool updateAvailable() const { return m_updateAvailable; }
    QString updateSummary() const { return m_updateSummary; }
    bool isWatching() const { return m_watching; }
    QString watchedPath() const { return m_watchedPath; }

    void startWatching(QString const& binaryPath = QString(), int debounceMs = 600);
    void stopWatching();
    void setSaveSessionCallback(std::function<void()> callback);
    void setPreRestartCallback(std::function<void()> callback);

    Q_INVOKABLE void dismissUpdate();
    Q_INVOKABLE bool restartToUpdate();

    // Testing helpers (never launch real processes or quit the test app when active).
    void setWatchedPathForTesting(QString const& filePath, int debounceMs = 40);
    void triggerUpdateAvailableForTesting(bool available, QString const& summary = QString());
    void checkForUpdateNowForTesting();
    void resetForTesting();
    bool restartRequestedForTesting() const { return m_restartRequestedForTesting; }
    QString lastRestartProgramForTesting() const { return m_lastRestartProgramForTesting; }

signals:
    void updateAvailableChanged();
    void beforeRestartRequested();
    void restartRequestedForTestingChanged();

private:
    void onWatchedPathChanged();
    void evaluateUpdate();
    void refreshFileWatch();
    void setUpdateAvailable(bool available, QString const& summary = QStringLiteral("Update ready"));

    QFileSystemWatcher m_watcher;
    QTimer m_debounceTimer;
    QString m_watchedPath;
    QString m_watchedDir;
    bool m_watching { false };
    bool m_updateAvailable { false };
    QString m_updateSummary { QStringLiteral("Update ready") };

    BinaryStamp m_baselineStamp;
    BinaryStamp m_latestStamp;
    BinaryStamp m_dismissedStamp;

    std::function<void()> m_saveSessionCallback;
    std::function<void()> m_preRestartCallback;
    bool m_testMode { false };
    bool m_restartRequestedForTesting { false };
    QString m_lastRestartProgramForTesting;
};

}
