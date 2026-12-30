#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <optional>

namespace Ravel {

// RAV-182: whether the welcome is on screen, and how far someone got in it. The choices themselves are
// ordinary settings, saved as they are made; this remembers only the place, in
// $XDG_STATE_HOME/ravel/onboarding.json, so a config.toml Ravel can't write never brings it back.
//
// It opens by itself only on a truly fresh profile (no config.toml, no session.json), or when it was
// closed halfway there. Once finished or skipped it never does again.
class OnboardingManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(bool open READ isOpen NOTIFY openChanged)
    Q_PROPERTY(bool completed READ isCompleted NOTIFY completedChanged)
    // Opened by someone who has used Ravel before, not on a first run.
    Q_PROPERTY(bool again READ isAgain NOTIFY openChanged)
    // Where it was left: 0 (the first screen) to 4, which steps were seen, the browsers bookmarks were
    // brought from, and the launcher this welcome connected.
    Q_PROPERTY(int step READ step NOTIFY progressChanged)
    Q_PROPERTY(QVariantList seen READ seen NOTIFY progressChanged)
    Q_PROPERTY(QStringList broughtFrom READ broughtFrom NOTIFY progressChanged)
    Q_PROPERTY(QString connected READ connected NOTIFY progressChanged)
    // What was set before the welcome changed anything, for "Not now" and "Keep AI off". Kept on disk
    // until the welcome is finished, so that closing Ravel halfway, or a crash, doesn't lose it.
    Q_PROPERTY(QVariantMap before READ before NOTIFY progressChanged)
    // The start page wears the icon and one line about the shortcut, until it is left.
    Q_PROPERTY(bool justFinished READ justFinished WRITE setJustFinished NOTIFY justFinishedChanged)

public:
    static constexpr int kOnboardingSchemaVersion = 1;
    static constexpr int kLastStep = 4;

    explicit OnboardingManager(QObject* parent);
    ~OnboardingManager() override = default;

    static OnboardingManager* instance();
    static OnboardingManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultStatePath();

    bool isOpen() const { return m_open; }
    bool isCompleted() const { return m_completed; }
    bool isAgain() const { return m_again; }
    int step() const { return m_step; }
    QVariantList seen() const { return m_seen; }
    QStringList broughtFrom() const { return m_broughtFrom; }
    QString connected() const { return m_connected; }
    QVariantMap before() const { return m_before; }
    bool justFinished() const { return m_justFinished; }
    void setJustFinished(bool justFinished);
    QString stateFilePath() const;

    Q_INVOKABLE void show(); // from the start when it was finished before, else where it was left
    Q_INVOKABLE void keepBefore(QVariantMap const& before); // written by the next saveProgress
    Q_INVOKABLE bool saveProgress(int step, QVariantList const& seen, QStringList const& broughtFrom, QString const& connected);
    // Finished or skipped: never by itself again. What was set before is only forgotten once the
    // settings are on disk: right away, or with `settingsSaved` false when they are saved later.
    Q_INVOKABLE bool complete(bool settingsSaved = true);
    Q_INVOKABLE void close();
    bool shouldAutoShow() const;
    // A first run that shows only Mini Ravel (RAV-304): the welcome waits for the main window, even if
    // settings or tabs have been saved by then.
    void waitForMainWindow();
    bool reloadStateFromDisk();
    void setPersistenceEnabled(bool enabled) { m_persistenceEnabled = enabled; }

    void setPathsForTesting(QString const& statePath, QString const& configPath, QString const& sessionPath);
    void clearTestingOverrides();

signals:
    void openChanged();
    void completedChanged();
    void progressChanged();
    void justFinishedChanged();

private:
    QString effectiveConfigPath() const;
    QString effectiveSessionPath() const;
    bool writeState() const;

    bool m_open { false };
    bool m_completed { false };
    bool m_again { false };
    bool m_unfinished { false }; // begun, and closed halfway
    bool m_justFinished { false };
    bool m_writeProtectedForNewerVersion { false };
    bool m_persistenceEnabled { true };
    int m_step { 0 };
    QVariantList m_seen;
    QStringList m_broughtFrom;
    QString m_connected;
    QVariantMap m_before;
    bool m_forgetBeforeOnceSaved { false };

    std::optional<QString> m_statePathOverride;
    std::optional<QString> m_configPathOverride;
    std::optional<QString> m_sessionPathOverride;
};

}
