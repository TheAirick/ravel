#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>

#include <optional>

namespace Ravel {

// First-run onboarding state manager ($XDG_STATE_HOME/ravel/onboarding.json) and
// non-destructive Linux launcher detector (RAV-12).
//
// Guarantees:
// - Stores completion strictly in $XDG_STATE_HOME/ravel/onboarding.json so read-only
//   or NixOS/Home-Manager managed config.toml never blocks marking setup complete.
// - Auto-shows ONLY on a truly fresh profile where onboarding.json is not completed AND
//   neither config.toml nor session.json already exists on disk.
// - Launcher discovery inspects $PATH only (zero subprocesses, zero side effects,
//   strictly distro-agnostic).
class OnboardingManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool open READ isOpen NOTIFY openChanged)
    Q_PROPERTY(bool completed READ isCompleted NOTIFY completedChanged)
    Q_PROPERTY(QVariantList detectedLaunchers READ detectedLaunchers NOTIFY detectedLaunchersChanged)
    Q_PROPERTY(QString stateFilePath READ stateFilePath NOTIFY statePathChanged)

public:
    static constexpr int kOnboardingSchemaVersion = 1;

    explicit OnboardingManager(QObject* parent);
    ~OnboardingManager() override = default;

    static OnboardingManager* instance();
    static OnboardingManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultStatePath();
    static QVariantList detectLaunchersInPathDirs(QStringList const& pathDirs);

    bool isOpen() const { return m_open; }
    bool isCompleted() const { return m_completed; }
    QVariantList detectedLaunchers() const { return m_detectedLaunchers; }
    QString stateFilePath() const;

    Q_INVOKABLE void openWizard();
    Q_INVOKABLE bool completeWizard();
    Q_INVOKABLE bool skipWizard();
    Q_INVOKABLE bool shouldAutoShow() const;
    Q_INVOKABLE void refreshDetectedLaunchers();
    Q_INVOKABLE bool reloadStateFromDisk();

    void setPathsForTesting(
        QString const& statePath,
        QString const& configPath,
        QString const& sessionPath);
    void setPathDirsForTesting(QStringList const& pathDirs);
    void clearTestingOverrides();

signals:
    void openChanged();
    void completedChanged();
    void detectedLaunchersChanged();
    void statePathChanged();

private:
    QString effectiveConfigPath() const;
    QString effectiveSessionPath() const;
    bool persistCompletedState();

    bool m_open { false };
    bool m_completed { false };
    QVariantList m_detectedLaunchers;

    std::optional<QString> m_statePathOverride;
    std::optional<QString> m_configPathOverride;
    std::optional<QString> m_sessionPathOverride;
    std::optional<QStringList> m_pathDirsOverride;
};

}
