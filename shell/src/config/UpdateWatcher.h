#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QProcessEnvironment>
#include <QQmlEngine>
#include <QString>
#include <QTimer>

#include <functional>
#include <sys/types.h>

namespace Ravel {

// Watches the running Ravel binary for on-disk updates (e.g. traditional in-place
// rebuilds/package upgrades AND atomic symlink swaps on immutable /nix/store
// systems such as NixOS and Home-Manager) and surfaces a quiet Ardia-style
// "Update ready — Restart" pill in SidebarTray.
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

    struct SymlinkTargetInfo {
        bool valid { false };
        QString canonicalPath;
        QString canonicalDir;
        QString canonicalFileName;
        BinaryStamp stamp;
    };

    // Non-default constructor ensures Qt6 QML_SINGLETON always routes via create() -> instance().
    explicit UpdateWatcher(bool standaloneForTesting, QObject* parent = nullptr);
    ~UpdateWatcher() override = default;

    static UpdateWatcher* instance();
    static UpdateWatcher* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static BinaryStamp probeBinary(QString const& filePath);
    static SymlinkTargetInfo probeSymlinkTarget(QString const& launchPath);
    static QString resolveLaunchEntryPath(
        QString const& runningCanonical,
        QString const& launchArg0,
        QString const& searchPathEnv = QString(),
        bool includeSystemFallbacks = true);
    static QString validatedLaunchWrapperPath(
        QString const& rawWrapperPath,
        QString const& requiredStorePrefix = QStringLiteral("/nix/store/"));
    static QProcessEnvironment sanitizedRestartEnvironment(
        QProcessEnvironment const& baseEnv,
        bool symlinkMode,
        QString const& runningCanonical,
        QString const& runningExecutableCanonical = QString());

    bool updateAvailable() const { return m_updateAvailable; }
    QString updateSummary() const { return m_updateSummary; }
    bool isWatching() const { return m_watching; }
    bool isSymlinkMode() const { return m_symlinkMode; }
    QString watchedPath() const { return m_watchedPath; }
    QString launchPath() const { return m_launchPath; }
    QString restartExecutablePath() const;

    void startWatching(
        QString const& binaryPath = QString(),
        int debounceMs = 600,
        QString const& launchArg0 = QString(),
        int pollIntervalMs = 5000);
    void stopWatching();
    void setSaveSessionCallback(std::function<void()> callback);
    void setPreRestartCallback(std::function<void()> callback);
    void setPrepareRestartCallback(std::function<bool(std::function<void()> onApproved, std::function<void()> onCancelled)> callback);

    Q_INVOKABLE void dismissUpdate();
    Q_INVOKABLE bool restartToUpdate();

    // Testing helpers (never launch real processes or quit the test app when active).
    void setWatchedPathForTesting(QString const& filePath, int debounceMs = 40);
    void setSymlinkWatchForTesting(
        QString const& runningBinaryPath,
        QString const& launchArg0,
        int pollIntervalMs = 50,
        int debounceMs = 30,
        QString const& searchPathEnv = QString(),
        QString const& requiredStorePrefix = QString());
    void triggerUpdateAvailableForTesting(bool available, QString const& summary = QString());
    void checkForUpdateNowForTesting();
    void resetForTesting();
    bool restartRequestedForTesting() const { return m_restartRequestedForTesting; }
    QString lastRestartProgramForTesting() const { return m_lastRestartProgramForTesting; }

signals:
    void updateAvailableChanged();
    void beforeRestartRequested();
    void restartFailed(QString const& message);
    void restartRequestedForTestingChanged();

private:
    void startWatchingSymlinkInternal(
        QString const& runningCanonical,
        QString const& launchArg0,
        int pollIntervalMs,
        int debounceMs,
        QString const& searchPathEnv,
        bool includeSystemFallbacks,
        QString const& requiredStorePrefix);
    SymlinkTargetInfo validatedSymlinkTarget(QString const& launchPath) const;
    void onWatchedPathChanged();
    void evaluateUpdate();
    void evaluateSymlinkUpdate();
    void refreshFileWatch();
    void setUpdateAvailable(bool available, QString const& summary = QStringLiteral("Update ready"));
    bool finishRestartToUpdate();

    QFileSystemWatcher m_watcher;
    QTimer m_debounceTimer;
    QTimer m_pollTimer;
    QString m_watchedPath;
    QString m_watchedDir;
    QString m_launchPath;
    QString m_runningCanonical;
    QString m_runningCanonicalDir;
    QString m_runningCanonicalFileName;
    QString m_requiredStorePrefix;
    QString m_latestCanonicalDir;
    QString m_dismissedCanonicalDir;
    bool m_symlinkMode { false };
    bool m_watching { false };
    bool m_updateAvailable { false };
    QString m_updateSummary { QStringLiteral("Update ready") };

    BinaryStamp m_baselineStamp;
    BinaryStamp m_latestStamp;
    BinaryStamp m_dismissedStamp;

    std::function<void()> m_saveSessionCallback;
    std::function<void()> m_preRestartCallback;
    std::function<bool(std::function<void()> onApproved, std::function<void()> onCancelled)> m_prepareRestartCallback;
    bool m_testMode { false };
    bool m_restartApprovedInFlight { false };
    bool m_restartRequestedForTesting { false };
    QString m_lastRestartProgramForTesting;
};

}
